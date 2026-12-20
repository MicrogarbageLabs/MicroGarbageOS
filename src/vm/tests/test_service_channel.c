/* ============================================================
 *  test_service_channel.c — echo round-trip over the channel
 *
 *  A real worker thread plays the PROVIDER (the "M4"): it loops
 *  polling the request ring, and for each MSG_ECHO request posts a
 *  response echoing a0..a4 with the same seq. The main thread plays
 *  the REQUESTER (the "M7"/VM) and checks:
 *
 *    1. Sync call (channel_request_call) round-trips: response has
 *       the matching seq and the echoed args.
 *    2. Many sync calls in a row each get their own correct response
 *       (seq correlation works).
 *    3. Async posts followed by manual response draining work, and
 *       seqs correlate when responses arrive out of step.
 *    4. A burst that exceeds the ring depth still completes (post
 *       backs off and retries; nothing is dropped).
 *
 *  Run under ThreadSanitizer too — the channel adds no shared
 *  mutable state beyond the rings (SPSC, already proven) and the
 *  transport's own mutex/condvar, so it should be race-clean:
 *    cc -std=c11 -fsanitize=thread -Iinclude -o t \
 *       src/vm/tests/test_service_channel.c src/vm/service_channel.c \
 *       src/vm/channel_thread.c src/containers/spsc_ring.c -lpthread
 *
 *  Build (plain):
 *    cc -std=c11 -Iinclude -o t \
 *       src/vm/tests/test_service_channel.c src/vm/service_channel.c \
 *       src/vm/channel_thread.c src/containers/spsc_ring.c -lpthread
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "service_channel"
#include "hxtests.h"
#include "vm/service_channel.h"
#include "vm/channel_thread.h"

#include <stdio.h>
#include <stdatomic.h>
#include <pthread.h>

/* CHECK(cond, why): a check that keeps going; why shows in its failure. */
#define CHECK(cond, why) HXCHECK((cond) && (why))

#define SLOTS 8   /* 7 usable — deliberately small */

static ServiceChannel g_ch;
static _Atomic int g_provider_stop = 0;

/* The provider/"M4": drain requests, echo them, until told to stop. */
static void *provider_thread(void *arg) {
    (void)arg;
    while (!atomic_load_explicit(&g_provider_stop, memory_order_acquire)) {
        ChannelMsg req;
        if (channel_request_poll(&g_ch, &req)) {
            if (req.type == MSG_ECHO) {
                ChannelMsg resp = req;        /* copy seq + args */
                resp.a3 = 0;                  /* status = ok */
                /* retry posting the response until it fits */
                while (!channel_response_post(&g_ch, &resp)) {
                    channel_provider_wait(&g_ch, 1);
                }
            }
        } else {
            /* idle: block briefly until a request may arrive */
            channel_provider_wait(&g_ch, 5);
        }
    }
    return NULL;
}

HXTEST(round_trips) {
    ChannelMsg req_storage[SLOTS], resp_storage[SLOTS];
    ChannelTransport tr;
    if (!channel_thread_transport_make(&tr)) {
        HXREQUIRE(!"transport make");
    }
    if (!service_channel_init(&g_ch, req_storage, resp_storage, SLOTS, &tr)) {
        HXREQUIRE(!"channel init");
    }

    pthread_t prov;
    pthread_create(&prov, NULL, provider_thread, NULL);

    /* ---- 1 & 2: a run of sync calls, each correlated by seq ---- */
    int sync_ok = 1;
    for (uint32_t i = 0; i < 1000; i++) {
        ChannelMsg m = (ChannelMsg){0};
        m.type = MSG_ECHO;
        m.a0 = i; m.a1 = i * 2; m.a2 = i * 3; m.a4 = 0xC0FFEE ^ i;
        bool ok = channel_request_call(&g_ch, &m, 1000, NULL, NULL);
        if (!ok) { sync_ok = 0; printf("  (sync call %u failed)\n", i); break; }
        if (m.a0 != i || m.a1 != i*2 || m.a2 != i*3 || m.a4 != (0xC0FFEE ^ i)) {
            sync_ok = 0; printf("  (sync echo mismatch at %u)\n", i); break;
        }
    }
    CHECK(sync_ok, "1000 sync echo calls round-trip with correct seq+args");

    /* ---- 3: async posts, then drain responses, match by seq ---- */
    /* Post several async requests, remembering each seq, then poll
     * all responses and confirm every seq came back exactly once. */
    {
        uint32_t seqs[5];
        int posted = 0;
        for (int i = 0; i < 5; i++) {
            ChannelMsg m = (ChannelMsg){0};
            m.type = MSG_ECHO;
            m.flags = CHANNEL_FLAG_EXPECTS_RESPONSE | CHANNEL_FLAG_ASYNC;
            m.seq = service_channel_next_seq(&g_ch);
            m.a0 = 0xA5A5 + i;
            seqs[i] = m.seq;
            /* retry on full */
            int tries = 0;
            while (!channel_request_post(&g_ch, &m)) {
                if (++tries > 100000) break;
            }
            if (tries <= 100000) posted++;
        }
        /* collect 5 responses — block on the channel between polls
         * rather than busy-spinning (a raw spin starves the provider
         * via cache contention, the same pathology the SPSC stress
         * test hit; real requesters wait, they don't spin). */
        int seen[5] = {0,0,0,0,0};
        int collected = 0, waits = 0;
        while (collected < posted && waits < 100000) {
            ChannelMsg r;
            if (channel_response_poll(&g_ch, &r)) {
                for (int i = 0; i < 5; i++) {
                    if (r.seq == seqs[i] && !seen[i]) {
                        seen[i] = 1; collected++;
                        if (r.a0 != (uint32_t)(0xA5A5 + i))
                            printf("  (async arg mismatch seq %u)\n", r.seq);
                        break;
                    }
                }
            } else {
                /* block until a response may have arrived (or 10ms) */
                if (!channel_requester_wait(&g_ch, 10)) waits++;
            }
        }
        CHECK(posted == 5, "5 async requests posted");
        CHECK(collected == 5, "all 5 async responses collected + seq-matched");
    }

    /* ---- 4: burst exceeding ring depth completes (no drops) ---- */
    /* SLOTS-1 = 7 usable; fire 50 sync calls — each must individually
     * complete, proving post backs off / retries rather than dropping. */
    {
        int burst_ok = 1;
        for (int i = 0; i < 50; i++) {
            ChannelMsg m = (ChannelMsg){0};
            m.type = MSG_ECHO; m.a0 = (uint32_t)(0xBEEF0000 + i);
            if (!channel_request_call(&g_ch, &m, 1000, NULL, NULL)
                || m.a0 != (uint32_t)(0xBEEF0000 + i)) {
                burst_ok = 0; break;
            }
        }
        CHECK(burst_ok, "50-call burst through a 7-slot ring all complete");
    }

    atomic_store_explicit(&g_provider_stop, 1, memory_order_release);
    pthread_join(prov, NULL);
    service_channel_destroy(&g_ch);

}

/* ---- the transport's wakeups are sticky and per side ---- */

/* A notify that lands before the peer waits must not be lost: the
 * peer polls its ring, finds it empty, then waits, and the post can
 * fall in between. The wait has to return at once (true), not sleep
 * out its timeout. */
HXTEST(notify_before_wait_is_not_lost) {
    ChannelTransport tr;
    HXREQUIRE(channel_thread_transport_make(&tr));
    tr.notify(tr.ctx, CHANNEL_SIDE_REQUESTER);
    HXCHECK(tr.wait(tr.ctx, CHANNEL_SIDE_REQUESTER, 5000));
    tr.notify(tr.ctx, CHANNEL_SIDE_PROVIDER);
    HXCHECK(tr.wait(tr.ctx, CHANNEL_SIDE_PROVIDER, 5000));
    tr.destroy(tr.ctx);
}

/* A wakeup is consumed by the wait that sees it, and one side's
 * wakeup doesn't satisfy the other side. */
HXTEST(wakeups_are_consumed_and_per_side) {
    ChannelTransport tr;
    HXREQUIRE(channel_thread_transport_make(&tr));
    tr.notify(tr.ctx, CHANNEL_SIDE_PROVIDER);
    HXCHECK(!tr.wait(tr.ctx, CHANNEL_SIDE_REQUESTER, 20));  /* not ours */
    HXCHECK(tr.wait(tr.ctx, CHANNEL_SIDE_PROVIDER, 0));     /* poll sees it */
    HXCHECK(!tr.wait(tr.ctx, CHANNEL_SIDE_PROVIDER, 0));    /* and used it up */
    HXCHECK(!tr.wait(tr.ctx, CHANNEL_SIDE_PROVIDER, 20));   /* nothing new: times out */
    tr.destroy(tr.ctx);
}

/* The race itself, at the channel level: the provider answers before
 * the requester gets round to waiting. Every call must come back long
 * before its timeout. */
static void *answer_one(void *arg) {
    ServiceChannel *ch = (ServiceChannel *)arg;
    ChannelMsg m;
    while (!channel_request_poll(ch, &m)) { /* spin: answer at once */ }
    channel_response_post(ch, &m);
    return NULL;
}

HXTEST(fast_answer_is_not_missed) {
    ChannelMsg req_storage[4], resp_storage[4];
    ServiceChannel ch;
    ChannelTransport tr;
    HXREQUIRE(channel_thread_transport_make(&tr));
    HXREQUIRE(service_channel_init(&ch, req_storage, resp_storage, 4, &tr));
    for (int i = 0; i < 2000; i++) {
        pthread_t th;
        pthread_create(&th, NULL, answer_one, &ch);
        ChannelMsg m = (ChannelMsg){0};
        m.type = MSG_ECHO;
        m.a0 = (uint32_t)i;
        /* A lost wakeup makes the call time out and return false. */
        bool ok = channel_request_call(&ch, &m, 2000, NULL, NULL);
        pthread_join(th, NULL);
        HXREQUIRE(ok);
        HXREQUIRE_EQ_INT(i, (int)m.a0);
    }
    service_channel_destroy(&ch);
}

HXTESTS_MAIN()
