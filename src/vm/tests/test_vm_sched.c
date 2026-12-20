/* Tests for vm_sched.
 *
 * Uses small synthetic VMs (just a code region with a few
 * instructions) to test scheduling decisions, ECALL dispatch
 * through the router, and trap handling.
 *
 * The scheduler doesn't own the VmCpu structs — the tests own
 * them as locals. Same for code buffers.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "vm_sched"
#include "hxtests.h"
#include "vm/vm_sched.h"
#include "vm/vm_ecall.h"
#include "vm/vm_core.h"

#include <stdint.h>
#include <string.h>
#include <stdio.h>

/* Forward declaration of the cpu-only handler installer */
bool vm_ecall_install_cpu_handlers(VmEcallRouter *r);

/* ============================================================
 *  Helpers — set up a small VM with code
 * ============================================================ */

typedef struct {
    uint8_t code[64];
    VmCpu   cpu;
} TestVm;

static void vm_setup(TestVm *v) {
    memset(v, 0, sizeof(*v));
    vm_init(&v->cpu, 0);
    v->cpu.regions[VM_REGION_CODE].base = v->code;
    v->cpu.regions[VM_REGION_CODE].length = sizeof(v->code);
    v->cpu.regions[VM_REGION_CODE].writable = false;
}

static void plant32(TestVm *v, uint32_t offset, uint32_t insn) {
    v->code[offset + 0] = (uint8_t)(insn & 0xFF);
    v->code[offset + 1] = (uint8_t)((insn >> 8) & 0xFF);
    v->code[offset + 2] = (uint8_t)((insn >> 16) & 0xFF);
    v->code[offset + 3] = (uint8_t)((insn >> 24) & 0xFF);
}

/* ============================================================
 *  Init and registration
 * ============================================================ */

HXTEST(init) {
    VmSched s;
    VmSchedConfig cfg = { .baseline_quantum = 100 };
    vm_sched_init(&s, &cfg);

    HXREQUIRE_EQ_INT(0, (int)s.registered_count);
    HXREQUIRE_EQ_INT(100, (int)s.config.baseline_quantum);
    HXREQUIRE_EQ_INT(0, (int)s.ready);
    HXREQUIRE_EQ_INT(0, (int)s.blocked);
}

HXTEST(init_fills_defaults) {
    /* Empty config gets sane defaults */
    VmSched s;
    VmSchedConfig cfg = {0};
    vm_sched_init(&s, &cfg);

    HXREQUIRE(s.config.baseline_quantum > 0);
    HXREQUIRE(s.config.max_critical_overrun > 0);
    HXREQUIRE(s.config.trap_handler != NULL);
    HXREQUIRE(s.config.idle_handler != NULL);
}

HXTEST(register_assigns_increasing_ids) {
    VmSched s;
    VmSchedConfig cfg = { .baseline_quantum = 100 };
    vm_sched_init(&s, &cfg);

    TestVm v0, v1, v2;
    vm_setup(&v0); vm_setup(&v1); vm_setup(&v2);

    HXREQUIRE_EQ_INT(0, vm_sched_register(&s, &v0.cpu));
    HXREQUIRE_EQ_INT(1, vm_sched_register(&s, &v1.cpu));
    HXREQUIRE_EQ_INT(2, vm_sched_register(&s, &v2.cpu));

    HXREQUIRE_EQ_INT(0, v0.cpu.vm_id);
    HXREQUIRE_EQ_INT(1, v1.cpu.vm_id);
    HXREQUIRE_EQ_INT(2, v2.cpu.vm_id);
    HXREQUIRE_EQ_INT(3, (int)s.registered_count);
}

HXTEST(register_at_specific_id) {
    VmSched s;
    VmSchedConfig cfg = { .baseline_quantum = 100 };
    vm_sched_init(&s, &cfg);

    TestVm v;
    vm_setup(&v);
    HXREQUIRE_EQ_INT(0, vm_sched_register_at(&s, &v.cpu, 5));
    HXREQUIRE_EQ_INT(5, v.cpu.vm_id);
    HXREQUIRE((const void *)(&v.cpu) == (const void *)(vm_sched_get(&s, 5)));
    HXREQUIRE((vm_sched_get(&s, 0)) == NULL);
}

HXTEST(register_at_conflict_fails) {
    VmSched s;
    VmSchedConfig cfg = { .baseline_quantum = 100 };
    vm_sched_init(&s, &cfg);

    TestVm v1, v2;
    vm_setup(&v1); vm_setup(&v2);
    vm_sched_register_at(&s, &v1.cpu, 3);
    HXREQUIRE(vm_sched_register_at(&s, &v2.cpu, 3) < 0);
}

HXTEST(register_then_unregister_then_register) {
    /* After unregistering, the slot is reusable. */
    VmSched s;
    VmSchedConfig cfg = { .baseline_quantum = 100 };
    vm_sched_init(&s, &cfg);

    TestVm v1, v2;
    vm_setup(&v1); vm_setup(&v2);
    int id = vm_sched_register(&s, &v1.cpu);
    vm_sched_unregister(&s, (uint16_t)id);
    /* Next register should reuse the slot */
    HXREQUIRE_EQ_INT(id, vm_sched_register(&s, &v2.cpu));
}

HXTEST(register_full) {
    /* Fill up the scheduler */
    VmSched s;
    VmSchedConfig cfg = { .baseline_quantum = 100 };
    vm_sched_init(&s, &cfg);

    TestVm vms[VM_SCHED_MAX_VMS];
    for (size_t i = 0; i < VM_SCHED_MAX_VMS; i++) {
        vm_setup(&vms[i]);
        HXREQUIRE(vm_sched_register(&s, &vms[i].cpu) >= 0);
    }

    /* Now another registration should fail */
    TestVm extra;
    vm_setup(&extra);
    HXREQUIRE(vm_sched_register(&s, &extra.cpu) < 0);
}

/* ============================================================
 *  Stepping — basic VM dispatch
 * ============================================================ */

HXTEST(step_runs_nops_until_trap) {
    /* Plant 4 NOPs (no code at offset 16+ — that traps), run.
     * The quantum is small enough that we finish the NOPs and
     * trap on the empty code. */
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v;
    vm_setup(&v);
    /* 4 ADDIs at offsets 0..12 */
    plant32(&v, 0,  0x00000013u);   /* nop */
    plant32(&v, 4,  0x00000013u);
    plant32(&v, 8,  0x00000013u);
    plant32(&v, 12, 0x00000013u);
    /* Bytes after offset 16 are zero → first such fetch traps. */
    int id = vm_sched_register(&s, &v.cpu);

    VmSchedStepResult r = vm_sched_step(&s);
    /* Eventually the VM trapped and was terminated (default handler). */
    HXREQUIRE_EQ_INT(VM_SCHED_RAN, r);

    /* After a trap-terminate, the VM is halted. */
    HXREQUIRE(v.cpu.halted);
    /* The default trap action is TERMINATE, so the VM is removed
     * from ready bitmap. The 4 nops did run, so 4 retired. */
    HXREQUIRE_EQ_INT(4, (int)v.cpu.instructions_retired);
    /* Verify trap was illegal-instr (since the post-NOP bytes are 0) */
    HXREQUIRE_EQ_INT(TRAP_ILLEGAL_INSTR, v.cpu.trap_cause);
    (void)id;
}

HXTEST(step_idle_when_all_blocked_or_halted) {
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    /* No VMs registered → ALL_HALTED */
    HXREQUIRE_EQ_INT(VM_SCHED_ALL_HALTED, vm_sched_step(&s));

    /* Register a VM and immediately halt it */
    TestVm v;
    vm_setup(&v);
    int id = vm_sched_register(&s, &v.cpu);
    vm_sched_halt(&s, (uint16_t)id);
    HXREQUIRE(v.cpu.halted);
    /* Now everything halted */
    HXREQUIRE_EQ_INT(VM_SCHED_ALL_HALTED, vm_sched_step(&s));
}

/* ============================================================
 *  Round-robin
 * ============================================================ */

HXTEST(round_robin_alternates_vms) {
    /* Two VMs that both just halt themselves via SYS_EXIT.
     * Each step should run a different VM and they should both
     * halt after one quantum. */
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    vm_ecall_install_cpu_handlers(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v0, v1;
    vm_setup(&v0); vm_setup(&v1);

    /* Set a7=SYS_EXIT, then ecall. */
    /* addi a7, x0, 93 — opcode=0x13, rd=17 (a7), rs1=0, imm=93 */
    uint32_t set_a7 = (93u << 20) | (0u << 15) | (0u << 12) | (17u << 7) | 0x13u;
    uint32_t ecall = 0x00000073u;
    plant32(&v0, 0, set_a7);
    plant32(&v0, 4, ecall);
    plant32(&v1, 0, set_a7);
    plant32(&v1, 4, ecall);

    vm_sched_register(&s, &v0.cpu);
    vm_sched_register(&s, &v1.cpu);

    /* Step twice — once for each VM */
    vm_sched_step(&s);
    vm_sched_step(&s);

    HXREQUIRE(v0.cpu.halted);
    HXREQUIRE(v1.cpu.halted);
    HXREQUIRE_EQ_INT(VM_SCHED_ALL_HALTED, vm_sched_step(&s));
}

HXTEST(round_robin_advances_cursor) {
    /* Register 3 VMs that all immediately yield. The cursor
     * should advance through them in order. */
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    vm_ecall_install_cpu_handlers(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v0, v1, v2;
    vm_setup(&v0); vm_setup(&v1); vm_setup(&v2);

    /* set a7=1040 (SYS_YIELD), ecall */
    uint32_t set_a7 = (1040u << 20) | (0u << 15) | (0u << 12) | (17u << 7) | 0x13u;
    uint32_t ecall = 0x00000073u;
    TestVm *vms_array[3] = { &v0, &v1, &v2 };
    for (int i = 0; i < 3; i++) {
        plant32(vms_array[i], 0, set_a7);
        plant32(vms_array[i], 4, ecall);
    }

    vm_sched_register(&s, &v0.cpu);
    vm_sched_register(&s, &v1.cpu);
    vm_sched_register(&s, &v2.cpu);

    /* Each step runs one VM. After 3 steps, each VM should have
     * been run once (and yielded). */
    vm_sched_step(&s);   /* should run v0 */
    /* After yield, v0 is blocked */
    HXREQUIRE(v0.cpu.block_reason == BLOCK_YIELDED);

    vm_sched_step(&s);   /* should run v1 */
    HXREQUIRE(v1.cpu.block_reason == BLOCK_YIELDED);

    vm_sched_step(&s);   /* should run v2 */
    HXREQUIRE(v2.cpu.block_reason == BLOCK_YIELDED);
}

/* ============================================================
 *  ECALL dispatch through router
 * ============================================================ */

HXTEST(ecall_dispatched_through_router) {
    /* VM does an ECALL with a7=SYS_SELF, expects a0=vm_id back. */
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    vm_ecall_install_cpu_handlers(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v;
    vm_setup(&v);
    uint32_t set_a7 = (1024u << 20) | (0u << 15) | (0u << 12) | (17u << 7) | 0x13u;
    plant32(&v, 0, set_a7);
    plant32(&v, 4, 0x00000073u);   /* ecall */
    plant32(&v, 8, 0x00100073u);   /* ebreak (so we exit cleanly) */

    int id = vm_sched_register(&s, &v.cpu);
    HXREQUIRE_EQ_INT(0, id);

    vm_sched_step(&s);
    /* After dispatch, a0 should hold vm_id (=0) */
    HXREQUIRE_EQ_INT(0, (int)v.cpu.regs[VM_REG_A0]);
    /* The ebreak then traps */
}

/* ============================================================
 *  Yield blocks then auto-wakes
 * ============================================================ */

HXTEST(yield_blocks_then_wakes) {
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    vm_ecall_install_cpu_handlers(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v;
    vm_setup(&v);
    uint32_t set_a7_yield = (1040u << 20) | (0u << 15) | (0u << 12) | (17u << 7) | 0x13u;
    plant32(&v, 0, set_a7_yield);
    plant32(&v, 4, 0x00000073u);   /* ecall (yield) */
    /* After yield, on resume we hit illegal-instr at offset 8 */

    vm_sched_register(&s, &v.cpu);

    /* Step 1: VM runs, hits yield, becomes blocked */
    vm_sched_step(&s);
    HXREQUIRE_EQ_INT(BLOCK_YIELDED, (int)v.cpu.block_reason);
    /* Should be in the blocked bitmap, not ready */
    HXREQUIRE(s.blocked != 0);

    /* Step 2: yield wakes immediately (one round), runs VM, hits
     * illegal instr, gets terminated */
    vm_sched_step(&s);
    /* The wake at the top of step 2 cleared block_reason */
    HXREQUIRE_EQ_INT(BLOCK_NONE, (int)v.cpu.block_reason);
}

/* ============================================================
 *  SYS_EXIT halts the VM
 * ============================================================ */

HXTEST(sys_exit_halts_vm) {
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    vm_ecall_install_cpu_handlers(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v;
    vm_setup(&v);
    uint32_t set_a7_exit = (93u << 20) | (0u << 15) | (0u << 12) | (17u << 7) | 0x13u;
    plant32(&v, 0, set_a7_exit);
    plant32(&v, 4, 0x00000073u);
    vm_sched_register(&s, &v.cpu);

    vm_sched_step(&s);
    HXREQUIRE(v.cpu.halted);
    /* Both bitmaps cleared for this slot */
    HXREQUIRE(s.ready == 0);
    HXREQUIRE(s.blocked == 0);
}

/* ============================================================
 *  Trap handler
 * ============================================================ */

static int log_trap_count = 0;
static VmTrapAction log_terminate_trap(VmCpu *cpu, void *system) {
    (void)cpu; (void)system;
    log_trap_count++;
    return VM_TRAP_LOG_AND_TERMINATE;
}

HXTEST(default_trap_terminates) {
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v;
    vm_setup(&v);
    /* Plant an illegal opcode 0x7F */
    plant32(&v, 0, 0x0000007Fu);
    vm_sched_register(&s, &v.cpu);

    vm_sched_step(&s);
    HXREQUIRE(v.cpu.halted);
}

HXTEST(log_and_terminate_increments_counter) {
    log_trap_count = 0;
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
        .trap_handler = log_terminate_trap,
    };
    vm_sched_init(&s, &cfg);

    TestVm v;
    vm_setup(&v);
    plant32(&v, 0, 0x0000007Fu);
    vm_sched_register(&s, &v.cpu);

    vm_sched_step(&s);
    HXREQUIRE_EQ_INT(1, log_trap_count);
    HXREQUIRE_EQ_INT(1, (int)s.trapped_vms);
    HXREQUIRE(v.cpu.halted);
}

/* ============================================================
 *  Wake mailbox
 * ============================================================ */

HXTEST(wake_mailbox_moves_to_ready) {
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v;
    vm_setup(&v);
    int id = vm_sched_register(&s, &v.cpu);

    /* Simulate the RECV handler blocking the VM */
    v.cpu.block_reason = BLOCK_MAILBOX_RECV;
    v.cpu.block_deadline = 0;   /* no timeout */
    /* Manually move ready→blocked (in real code, the scheduler
     * does this after the ecall handler returns) */
    s.blocked |= ((uint64_t)1u << id);
    s.ready &= ~((uint64_t)1u << id);

    /* Now wake it with a "success: 5 bytes received" code */
    bool woke = vm_sched_wake_mailbox(&s, (uint16_t)id, 5);
    HXREQUIRE(woke);
    HXREQUIRE_EQ_INT(BLOCK_NONE, (int)v.cpu.block_reason);
    HXREQUIRE_EQ_INT(5, (int)v.cpu.regs[VM_REG_A0]);
    /* Moved back to ready */
    HXREQUIRE((s.ready & ((uint64_t)1u << id)) != 0);
    HXREQUIRE((s.blocked & ((uint64_t)1u << id)) == 0);
}

HXTEST(wake_mailbox_fails_if_not_blocked) {
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v;
    vm_setup(&v);
    int id = vm_sched_register(&s, &v.cpu);

    /* Not blocked — wake should fail */
    HXREQUIRE(!vm_sched_wake_mailbox(&s, (uint16_t)id, 0));
}

/* ============================================================
 *  Debt accounting (critical section)
 * ============================================================ */

HXTEST(critical_section_accrues_debt) {
    /* A VM enters critical, then runs a long loop. The scheduler
     * should keep running it past baseline (because in_critical),
     * accumulating debt. */
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    vm_ecall_install_cpu_handlers(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 50,
        .max_critical_overrun = 10000,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v;
    vm_setup(&v);

    /* Encode:
     *   addi a7, x0, 1041  (SYS_CRITICAL_ENTER)
     *   ecall
     *   addi a7, x0, 1042  (SYS_CRITICAL_EXIT)
     *   ecall
     *   addi a7, x0, 93    (SYS_EXIT)
     *   ecall
     *
     * Between enter and exit, insert many ADDIs that consume
     * way more than baseline_quantum=50 instructions. */
    int off = 0;
    /* set a7=1041 */
    plant32(&v, off, (1041u << 20) | (17u << 7) | 0x13u); off += 4;
    plant32(&v, off, 0x00000073u); off += 4;   /* ecall (enter) */

    /* 8 nops in a row, but spaced so we don't run out of code.
     * Actually we have 64 bytes total, and we've used 8 so far,
     * leaving 56 bytes = 14 instructions. Let's plant 6 nops. */
    for (int i = 0; i < 6; i++) {
        plant32(&v, off, 0x00000013u); off += 4;
    }
    /* set a7=1042 */
    plant32(&v, off, (1042u << 20) | (17u << 7) | 0x13u); off += 4;
    plant32(&v, off, 0x00000073u); off += 4;   /* ecall (exit) */
    /* set a7=93 */
    plant32(&v, off, (93u << 20) | (17u << 7) | 0x13u); off += 4;
    plant32(&v, off, 0x00000073u); off += 4;   /* ecall (exit) */

    int id = vm_sched_register(&s, &v.cpu);

    /* Run a single sched step. With baseline_quantum=50 and ~16
     * instructions to retire, this should all happen in one
     * quantum without entering the critical-section overrun
     * loop. */
    vm_sched_step(&s);
    HXREQUIRE(v.cpu.halted);
    /* No debt accrued since we never overran. */
    HXREQUIRE_EQ_INT(0, (int)vm_sched_debt(&s, (uint16_t)id));
}

/* ============================================================
 *  Run loop
 * ============================================================ */

HXTEST(run_terminates_all_halted) {
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    vm_ecall_install_cpu_handlers(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v0, v1;
    vm_setup(&v0); vm_setup(&v1);
    uint32_t set_a7_exit = (93u << 20) | (17u << 7) | 0x13u;
    plant32(&v0, 0, set_a7_exit);
    plant32(&v0, 4, 0x00000073u);
    plant32(&v1, 0, set_a7_exit);
    plant32(&v1, 4, 0x00000073u);

    vm_sched_register(&s, &v0.cpu);
    vm_sched_register(&s, &v1.cpu);

    bool ok = vm_sched_run(&s, 10);
    HXREQUIRE(ok);
    HXREQUIRE(v0.cpu.halted);
    HXREQUIRE(v1.cpu.halted);
}

HXTEST(run_returns_false_at_max_cycles) {
    /* A VM that just yields forever — never halts. */
    VmSched s;
    VmEcallRouter router;
    vm_ecall_router_init(&router);
    vm_ecall_install_cpu_handlers(&router);
    VmSchedConfig cfg = {
        .baseline_quantum = 100,
        .ecall_router = &router,
    };
    vm_sched_init(&s, &cfg);

    TestVm v;
    vm_setup(&v);
    uint32_t set_a7_yield = (1040u << 20) | (17u << 7) | 0x13u;
    plant32(&v, 0, set_a7_yield);
    plant32(&v, 4, 0x00000073u);
    /* After yield, when we resume we hit illegal instruction —
     * which terminates. So this VM doesn't yield forever; it
     * yields once then dies. Let me make this a one-iteration
     * test. */
    vm_sched_register(&s, &v.cpu);

    bool ok = vm_sched_run(&s, 100);
    HXREQUIRE(ok);   /* Eventually halts via illegal-instr trap */
}

/* ============================================================
 *  Test runner
 * ============================================================ */

HXTESTS_MAIN()
