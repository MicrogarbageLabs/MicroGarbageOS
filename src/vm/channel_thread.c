/* ============================================================
 *  channel_thread.c — desktop (pthread) transport backend
 *
 *  Implements ChannelTransport's notify/wait/destroy with one mutex,
 *  one condition variable and a pending flag per side:
 *
 *    notify(to):  lock, mark `to` pending, broadcast, unlock.
 *    wait(self):  lock, sleep until `self` is pending (or the timeout),
 *                 clear it, unlock; true if it was pending.
 *
 *  The flag is what prevents lost wakeups. A side polls its ring,
 *  finds it empty and calls wait; a post that lands in between has
 *  already marked it pending, so wait returns at once instead of
 *  sleeping through the post. (An earlier version read a shared
 *  generation counter on entry to wait, i.e. after the poll, and so
 *  slept out its whole timeout when that happened.) A wakeup can still
 *  find the ring already drained; the caller re-polls and waits again.
 *
 *  This backend is desktop-only. The H745 backend (HSEM/IPI) is a
 *  separate file built at MCU bring-up.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

/* clock_gettime / CLOCK_REALTIME need POSIX.1-2001. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "vm/service_channel.h"

#include <stdlib.h>
#include <pthread.h>
#include <errno.h>
#include <time.h>

typedef struct {
    pthread_mutex_t mtx;
    pthread_cond_t  cv;
    bool            pending[2];   /* per ChannelSide: notified, not yet waited */
} ThreadTransport;

static void tt_notify(void *ctx, ChannelSide to) {
    ThreadTransport *t = (ThreadTransport *)ctx;
    pthread_mutex_lock(&t->mtx);
    t->pending[to] = true;
    pthread_cond_broadcast(&t->cv);   /* both sides share the condvar */
    pthread_mutex_unlock(&t->mtx);
}

static bool tt_wait(void *ctx, ChannelSide self, uint32_t timeout_ms) {
    ThreadTransport *t = (ThreadTransport *)ctx;
    pthread_mutex_lock(&t->mtx);

    if (timeout_ms == UINT32_MAX) {
        while (!t->pending[self])
            pthread_cond_wait(&t->cv, &t->mtx);
    } else if (timeout_ms > 0) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec  += timeout_ms / 1000u;
        ts.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }

        int rc = 0;
        while (!t->pending[self] && rc == 0)
            rc = pthread_cond_timedwait(&t->cv, &t->mtx, &ts);
    }
    /* timeout_ms == 0: don't block, just report (and consume) a wakeup. */

    bool woken = t->pending[self];
    t->pending[self] = false;
    pthread_mutex_unlock(&t->mtx);
    return woken;
}

static void tt_destroy(void *ctx) {
    ThreadTransport *t = (ThreadTransport *)ctx;
    if (!t) return;
    pthread_cond_destroy(&t->cv);
    pthread_mutex_destroy(&t->mtx);
    free(t);
}

/* Build a thread transport. Returns false on alloc failure. The
 * returned transport's ctx is heap-owned and freed by destroy. */
bool channel_thread_transport_make(ChannelTransport *out) {
    if (!out) return false;
    ThreadTransport *t = calloc(1, sizeof(*t));
    if (!t) return false;
    if (pthread_mutex_init(&t->mtx, NULL) != 0) { free(t); return false; }
    if (pthread_cond_init(&t->cv, NULL) != 0) {
        pthread_mutex_destroy(&t->mtx); free(t); return false;
    }
    out->notify  = tt_notify;
    out->wait    = tt_wait;
    out->destroy = tt_destroy;
    out->ctx     = t;
    return true;
}
