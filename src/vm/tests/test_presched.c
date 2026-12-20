/* Tests for presched — the preemptive scheduler skeleton (step 1).
 *
 * Validates the bare round-robin preemption mechanism: tasks run in
 * their own threads, a systick preempts the running task mid-body, and
 * the CPU rotates round-robin. We check that (a) every task completes
 * all its work (no starvation/deadlock), (b) the systick fired and
 * switched (preemption actually happened), and (c) work interleaves
 * rather than running serially (true mid-body preemption).
 *
 * POSIX (Linux/Cygwin): the timer-signal mechanism is exercised for
 * real here. Native Windows: the SuspendThread path is compile-checked
 * but this test's timing assertions are validated on the user's
 * machine (same boundary as channel_win32 / waveout).
 *
 * Link: -lrt -lpthread on POSIX.
 *
 * Public domain (CC0). No warranty.
 */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "presched"
#include "hxtests.h"
#include <stdint.h>
#include "vm/presched.h"

#include <stdio.h>
#include <stdatomic.h>

#define NTASKS  4
#define CHUNKS  5

static atomic_int g_progress[NTASKS];
static atomic_int g_order[256];
static atomic_int g_order_n;

static void reset_state(void) {
    for (int i = 0; i < NTASKS; i++) atomic_store(&g_progress[i], 0);
    atomic_store(&g_order_n, 0);
}

/* Each task does CHUNKS work-chunks; after each it records its id in a
 * shared order log. Interleaved ids => preemption rotated the CPU. */
static void worker(void *arg) {
    int id = (int)(intptr_t)arg;
    for (int c = 0; c < CHUNKS; c++) {
        volatile unsigned long x = 0;
        for (unsigned long i = 0; i < 20000000UL; i++) x += i;
        int n = atomic_fetch_add(&g_order_n, 1);
        if (n < 256) atomic_store(&g_order[n], id);
        atomic_fetch_add(&g_progress[id], 1);
    }
}

HXTEST(all_tasks_complete) {
    reset_state();
    PreSched *s = presched_create(1000);   /* 1ms systick */
    HXREQUIRE((s) != NULL);
    for (long i = 0; i < NTASKS; i++)
        HXREQUIRE(presched_add_task(s, worker, (void *)(intptr_t)i) == (int)i);
    presched_run(s);
    for (int i = 0; i < NTASKS; i++)
        HXREQUIRE_EQ_INT(CHUNKS, atomic_load(&g_progress[i]));   /* none starved */
    presched_destroy(s);
}

HXTEST(preemption_actually_switches) {
    reset_state();
    PreSched *s = presched_create(1000);
    for (long i = 0; i < NTASKS; i++) presched_add_task(s, worker, (void *)(intptr_t)i);
    presched_run(s);
    /* the systick fired and the scheduler made context switches */
    HXREQUIRE(presched_total_ticks(s) > 0);
    HXREQUIRE(presched_switches(s) > 0);
    presched_destroy(s);
}

HXTEST(work_interleaves) {
    reset_state();
    PreSched *s = presched_create(1000);
    for (long i = 0; i < NTASKS; i++) presched_add_task(s, worker, (void *)(intptr_t)i);
    presched_run(s);
    /* Count how many times the running task id CHANGES between adjacent
     * log entries. Serial execution (0000011111...) would have only
     * NTASKS-1 changes; true preemption interleaves, giving many more. */
    int n = atomic_load(&g_order_n);
    int changes = 0;
    for (int i = 1; i < n && i < 256; i++)
        if (atomic_load(&g_order[i]) != atomic_load(&g_order[i - 1])) changes++;
    HXREQUIRE(changes > NTASKS);   /* far more interleaving than serial */
    presched_destroy(s);
}

HXTEST(single_task_runs) {
    /* a lone task with no one to round-robin against still completes */
    reset_state();
    PreSched *s = presched_create(1000);
    presched_add_task(s, worker, (void *)(intptr_t)0);
    presched_run(s);
    HXREQUIRE_EQ_INT(CHUNKS, atomic_load(&g_progress[0]));
    presched_destroy(s);
}

HXTEST(repeated_runs_no_deadlock) {
    /* run the whole thing several times; a timing-dependent deadlock
     * would hang the suite (caught by the harness/timeout). */
    for (int rep = 0; rep < 5; rep++) {
        reset_state();
        PreSched *s = presched_create(500);   /* 0.5ms: more switches */
        for (long i = 0; i < NTASKS; i++) presched_add_task(s, worker, (void *)(intptr_t)i);
        presched_run(s);
        for (int i = 0; i < NTASKS; i++)
            HXREQUIRE_EQ_INT(CHUNKS, atomic_load(&g_progress[i]));
        presched_destroy(s);
    }
}

/* ---- priority (step 2) ----------------------------------------
 * A high-priority task and a low-priority task. Strict priority means
 * the HIGH task runs to completion before the LOW task makes more than
 * negligible progress — the low task is starved until the high is done.
 * We record, at the moment the HIGH task finishes, how far the LOW
 * task got; it should be ~0. */
static atomic_int g_low_progress_at_high_done;
static atomic_int g_high_done;

static void high_task(void *arg) {
    (void)arg;
    for (int c = 0; c < CHUNKS; c++) {
        volatile unsigned long x = 0;
        for (unsigned long i = 0; i < 20000000UL; i++) x += i;
    }
    /* snapshot the low task's progress the instant high finishes */
    atomic_store(&g_low_progress_at_high_done, atomic_load(&g_progress[1]));
    atomic_store(&g_high_done, 1);
}
static void low_task(void *arg) {
    (void)arg;
    for (int c = 0; c < CHUNKS; c++) {
        volatile unsigned long x = 0;
        for (unsigned long i = 0; i < 20000000UL; i++) x += i;
        atomic_fetch_add(&g_progress[1], 1);   /* reuse slot 1 */
    }
}

HXTEST(strict_priority_starves_lower) {
    reset_state();
    atomic_store(&g_low_progress_at_high_done, -1);
    atomic_store(&g_high_done, 0);

    PreSched *s = presched_create(1000);
    /* high at a higher level than low */
    presched_add_task_prio(s, high_task, NULL, PRESCHED_PRIO_MAX);
    presched_add_task_prio(s, low_task,  NULL, PRESCHED_PRIO_MIN);
    presched_run(s);

    HXREQUIRE(atomic_load(&g_high_done) == 1);
    /* low made no progress while high was running (strict priority) */
    HXREQUIRE_EQ_INT(0, atomic_load(&g_low_progress_at_high_done));
    /* but low DID complete once high was gone */
    HXREQUIRE_EQ_INT(CHUNKS, atomic_load(&g_progress[1]));
    presched_destroy(s);
}

/* Equal-priority tasks still round-robin (interleave), even at a
 * non-default level. */
HXTEST(equal_priority_round_robins) {
    reset_state();
    PreSched *s = presched_create(1000);
    for (long i = 0; i < NTASKS; i++)
        presched_add_task_prio(s, worker, (void *)(intptr_t)i, PRESCHED_PRIO_MAX);
    presched_run(s);
    int n = atomic_load(&g_order_n), changes = 0;
    for (int i = 1; i < n && i < 256; i++)
        if (atomic_load(&g_order[i]) != atomic_load(&g_order[i - 1])) changes++;
    HXREQUIRE(changes > NTASKS);   /* interleaved, not serial */
    for (int i = 0; i < NTASKS; i++)
        HXREQUIRE_EQ_INT(CHUNKS, atomic_load(&g_progress[i]));
    presched_destroy(s);
}


/* ---- block / wake / sleep (step 3) ---- */
static PreSched *g_bw;
static atomic_int g_sig, g_cons_done, g_prod_done, g_ran_early;
static void bw_consumer(void *a){ (void)a;
  while(!atomic_load(&g_sig)) presched_block(g_bw);
  atomic_store(&g_cons_done,1); }
static void bw_producer(void *a){ (void)a;
  volatile unsigned long x=0; for(unsigned long i=0;i<40000000UL;i++)x+=i;
  if(atomic_load(&g_cons_done)) atomic_store(&g_ran_early,1);
  atomic_store(&g_sig,1); presched_wake(g_bw,0); atomic_store(&g_prod_done,1); }
HXTEST(block_wake){
  atomic_store(&g_sig,0);atomic_store(&g_cons_done,0);atomic_store(&g_prod_done,0);atomic_store(&g_ran_early,0);
  g_bw=presched_create(1000);
  presched_add_task(g_bw,bw_consumer,NULL); presched_add_task(g_bw,bw_producer,NULL);
  presched_run(g_bw);
  HXREQUIRE(atomic_load(&g_cons_done)); HXREQUIRE(atomic_load(&g_prod_done)); HXREQUIRE(!atomic_load(&g_ran_early));
  presched_destroy(g_bw); }
static atomic_int g_sleep_done, g_busy_prog;
static void sleeper_t(void *a){ (void)a; presched_sleep(g_bw,50); atomic_store(&g_sleep_done,1); }
static void busy_t(void *a){ (void)a; for(int c=0;c<3;c++){volatile unsigned long x=0;for(unsigned long i=0;i<20000000UL;i++)x+=i;atomic_fetch_add(&g_busy_prog,1);} }
HXTEST(sleep){
  atomic_store(&g_sleep_done,0);atomic_store(&g_busy_prog,0);
  g_bw=presched_create(1000); presched_add_task(g_bw,sleeper_t,NULL); presched_add_task(g_bw,busy_t,NULL);
  presched_run(g_bw);
  HXREQUIRE(atomic_load(&g_sleep_done)); HXREQUIRE_EQ_INT(3, atomic_load(&g_busy_prog));
  presched_destroy(g_bw); }
HXTEST(lone_sleeper_wakes){
  atomic_store(&g_sleep_done,0);
  g_bw=presched_create(1000); presched_add_task(g_bw,sleeper_t,NULL);
  presched_run(g_bw);
  HXREQUIRE(atomic_load(&g_sleep_done));   /* the case that deadlocked the old core */
  presched_destroy(g_bw); }

/* Two tasks hand a token back and forth, each blocking until the other
 * wakes it, while a third task spins so the systick keeps preempting.
 * Every hand-off is a block racing a wake, and a preemption can land
 * anywhere in between: a scheduler that loses a wake, or parks a task
 * the dispatcher thinks is running, hangs here (the harness times it
 * out). */
#define PP_ROUNDS 300
static atomic_int g_token, g_pp_done, g_pp_count[2];
static void pp_task(void *a) {
  int me = (int)(intptr_t)a, other = 1 - me;
  for (int r = 0; r < PP_ROUNDS; r++) {
    while (atomic_load(&g_token) != me) presched_block(g_bw);
    atomic_fetch_add(&g_pp_count[me], 1);
    atomic_store(&g_token, other);
    presched_wake(g_bw, other);
  }
  atomic_fetch_add(&g_pp_done, 1);
}
static void pp_spinner(void *a) { (void)a;
  while (atomic_load(&g_pp_done) < 2) { volatile unsigned long x = 0; for (unsigned long i = 0; i < 10000UL; i++) x += i; } }
HXTEST(block_wake_ping_pong){
  atomic_store(&g_token, 0); atomic_store(&g_pp_done, 0);
  atomic_store(&g_pp_count[0], 0); atomic_store(&g_pp_count[1], 0);
  g_bw = presched_create(1000);
  presched_add_task(g_bw, pp_task, (void *)(intptr_t)0);
  presched_add_task(g_bw, pp_task, (void *)(intptr_t)1);
  presched_add_task(g_bw, pp_spinner, NULL);
  presched_run(g_bw);
  HXREQUIRE_EQ_INT(PP_ROUNDS, atomic_load(&g_pp_count[0]));
  HXREQUIRE_EQ_INT(PP_ROUNDS, atomic_load(&g_pp_count[1]));
  presched_destroy(g_bw); }

HXTESTS_MAIN()
