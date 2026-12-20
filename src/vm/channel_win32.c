/* ============================================================
 *  channel_win32.c — native Windows transport backend
 *
 *  The native-Windows twin of channel_thread.c. Implements the SAME
 *  ChannelTransport notify/wait/destroy contract and the SAME
 *  per-side pending-flag logic, but with Win32 primitives instead of
 *  pthreads, so audio works in a standalone mingw .exe with no
 *  pthread/Cygwin dependency:
 *
 *    pthread_mutex_t      -> CRITICAL_SECTION
 *    pthread_cond_t       -> CONDITION_VARIABLE   (Vista+)
 *    pthread_cond_*wait   -> SleepConditionVariableCS
 *    pthread_cond_broadcast-> WakeAllConditionVariable
 *
 *  Exposes channel_thread_transport_make() — the SAME name as the
 *  pthread backend — so callers don't branch. The build links EITHER
 *  channel_thread.c (POSIX/Cygwin) OR this file (native Windows),
 *  never both.
 *
 *  IMPORTANT: this uses Win32 threads directly (no pthread shim), so
 *  it does NOT pull in libwinpthread — keeping a -static single-file
 *  .exe clean for distribution.
 *
 *  Tested: the service_channel and audio_service suites run against
 *  it in the windows target (hxci, natively in CI and under wine).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "vm/service_channel.h"

#if defined(_WIN32)

#include <windows.h>
#include <stdlib.h>

typedef struct {
    CRITICAL_SECTION   cs;
    CONDITION_VARIABLE cv;
    bool               pending[2];   /* per ChannelSide: notified, not yet waited */
} Win32Transport;

static void wt_notify(void *ctx, ChannelSide to) {
    Win32Transport *t = (Win32Transport *)ctx;
    EnterCriticalSection(&t->cs);
    t->pending[to] = true;
    WakeAllConditionVariable(&t->cv);   /* both sides share the condvar */
    LeaveCriticalSection(&t->cs);
}

static bool wt_wait(void *ctx, ChannelSide self, uint32_t timeout_ms) {
    Win32Transport *t = (Win32Transport *)ctx;
    EnterCriticalSection(&t->cs);

    /* SleepConditionVariableCS releases cs while waiting and re-takes
     * it on wake, and can wake spuriously, so loop on the flag. A
     * finite timeout is a deadline, so spurious wakeups don't restart
     * it. timeout_ms == 0 doesn't block: it just reports (and
     * consumes) a pending wakeup. */
    if (timeout_ms > 0) {
        bool forever = (timeout_ms == UINT32_MAX);
        ULONGLONG deadline = GetTickCount64() + (ULONGLONG)timeout_ms;
        while (!t->pending[self]) {
            DWORD this_wait = INFINITE;
            if (!forever) {
                ULONGLONG now = GetTickCount64();
                if (now >= deadline) break;          /* timed out */
                this_wait = (DWORD)(deadline - now);
            }
            if (!SleepConditionVariableCS(&t->cv, &t->cs, this_wait)
                && GetLastError() != ERROR_TIMEOUT)
                break;                               /* error: give up */
        }
    }

    bool woken = t->pending[self];
    t->pending[self] = false;
    LeaveCriticalSection(&t->cs);
    return woken;
}

static void wt_destroy(void *ctx) {
    Win32Transport *t = (Win32Transport *)ctx;
    if (!t) return;
    DeleteCriticalSection(&t->cs);
    /* CONDITION_VARIABLE needs no explicit destroy on Win32. */
    free(t);
}

bool channel_thread_transport_make(ChannelTransport *out) {
    if (!out) return false;
    Win32Transport *t = calloc(1, sizeof(*t));
    if (!t) return false;
    InitializeCriticalSection(&t->cs);
    InitializeConditionVariable(&t->cv);
    out->notify  = wt_notify;
    out->wait    = wt_wait;
    out->destroy = wt_destroy;
    out->ctx     = t;
    return true;
}

#endif /* _WIN32 */
