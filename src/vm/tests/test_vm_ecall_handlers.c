/* Tests for the cpu-only ECALL handlers:
 *   vm_handle_exit
 *   vm_handle_self
 *   vm_handle_yield
 *   vm_handle_critical_enter
 *   vm_handle_critical_exit
 *
 * Plus the bulk-installer vm_ecall_install_cpu_handlers.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "vm_ecall_handlers"
#include "hxtests.h"
#include "vm/vm_ecall.h"
#include "vm/vm_core.h"

#include <stdint.h>
#include <string.h>
#include <stdio.h>

/* Forward declarations of the handler functions and installer
 * (they're defined in vm_ecall_handlers.c but not currently
 * declared in any header). */
void vm_handle_exit(VmCpu *cpu, void *system);
void vm_handle_self(VmCpu *cpu, void *system);
void vm_handle_yield(VmCpu *cpu, void *system);
void vm_handle_critical_enter(VmCpu *cpu, void *system);
void vm_handle_critical_exit(VmCpu *cpu, void *system);
bool vm_ecall_install_cpu_handlers(VmEcallRouter *r);

/* ============================================================
 *  SYS_EXIT
 * ============================================================ */

HXTEST(exit_sets_halted) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    HXREQUIRE(!cpu.halted);
    vm_handle_exit(&cpu, NULL);
    HXREQUIRE(cpu.halted);
}

HXTEST(exit_null_safe) {
    vm_handle_exit(NULL, NULL);
    /* No crash = pass */
}

/* ============================================================
 *  SYS_SELF
 * ============================================================ */

HXTEST(self_returns_vm_id) {
    VmCpu cpu;
    vm_init(&cpu, 42);
    vm_handle_self(&cpu, NULL);
    HXREQUIRE_EQ_INT(42, (int)cpu.regs[VM_REG_A0]);
}

HXTEST(self_works_for_zero_id) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    cpu.regs[VM_REG_A0] = 0xCCCC;   /* pre-fill to verify write */
    vm_handle_self(&cpu, NULL);
    HXREQUIRE_EQ_INT(0, (int)cpu.regs[VM_REG_A0]);
}

HXTEST(self_for_large_id) {
    VmCpu cpu;
    vm_init(&cpu, 0xFFFF);   /* maximum uint16_t */
    vm_handle_self(&cpu, NULL);
    HXREQUIRE_EQ_INT(0xFFFF, (int)cpu.regs[VM_REG_A0]);
}

/* ============================================================
 *  SYS_YIELD
 * ============================================================ */

HXTEST(yield_sets_block_reason) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    HXREQUIRE_EQ_INT(BLOCK_NONE, cpu.block_reason);
    vm_handle_yield(&cpu, NULL);
    HXREQUIRE_EQ_INT(BLOCK_YIELDED, cpu.block_reason);
    HXREQUIRE_EQ_INT(0, (int)cpu.regs[VM_REG_A0]);
}

HXTEST(yield_does_not_halt) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    vm_handle_yield(&cpu, NULL);
    HXREQUIRE(!cpu.halted);
}

/* ============================================================
 *  SYS_CRITICAL_ENTER
 * ============================================================ */

HXTEST(critical_enter_succeeds) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    HXREQUIRE(!cpu.in_critical);
    vm_handle_critical_enter(&cpu, NULL);
    HXREQUIRE(cpu.in_critical);
    HXREQUIRE_EQ_INT(0, (int)cpu.regs[VM_REG_A0]);
}

HXTEST(critical_enter_rejects_nested) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    vm_handle_critical_enter(&cpu, NULL);
    /* Try to enter again — should get -EBUSY */
    vm_handle_critical_enter(&cpu, NULL);
    HXREQUIRE(cpu.in_critical);   /* still in critical */
    HXREQUIRE_EQ_INT((int)(uint32_t)-VM_EBUSY, (int)cpu.regs[VM_REG_A0]);
}

/* ============================================================
 *  SYS_CRITICAL_EXIT
 * ============================================================ */

HXTEST(critical_exit_succeeds) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    cpu.in_critical = true;
    vm_handle_critical_exit(&cpu, NULL);
    HXREQUIRE(!cpu.in_critical);
    HXREQUIRE_EQ_INT(0, (int)cpu.regs[VM_REG_A0]);
}

HXTEST(critical_exit_rejects_when_not_in_critical) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    /* Not in critical — exit should fail */
    vm_handle_critical_exit(&cpu, NULL);
    HXREQUIRE(!cpu.in_critical);
    HXREQUIRE_EQ_INT((int)(uint32_t)-VM_EINVAL, (int)cpu.regs[VM_REG_A0]);
}

HXTEST(critical_enter_exit_round_trip) {
    VmCpu cpu;
    vm_init(&cpu, 0);

    vm_handle_critical_enter(&cpu, NULL);
    HXREQUIRE(cpu.in_critical);

    vm_handle_critical_exit(&cpu, NULL);
    HXREQUIRE(!cpu.in_critical);

    /* Can re-enter after exit */
    vm_handle_critical_enter(&cpu, NULL);
    HXREQUIRE(cpu.in_critical);
}

/* ============================================================
 *  Bulk installer
 * ============================================================ */

HXTEST(install_registers_all) {
    VmEcallRouter r;
    vm_ecall_router_init(&r);
    HXREQUIRE(vm_ecall_install_cpu_handlers(&r));

    /* Verify each handler is in the right slot */
    HXREQUIRE(r.linux_slots[SYS_EXIT] == vm_handle_exit);
    HXREQUIRE(r.vm_slots[SYS_SELF - VM_ECALL_VM_RANGE_START]
           == vm_handle_self);
    HXREQUIRE(r.vm_slots[SYS_YIELD - VM_ECALL_VM_RANGE_START]
           == vm_handle_yield);
    HXREQUIRE(r.vm_slots[SYS_CRITICAL_ENTER - VM_ECALL_VM_RANGE_START]
           == vm_handle_critical_enter);
    HXREQUIRE(r.vm_slots[SYS_CRITICAL_EXIT - VM_ECALL_VM_RANGE_START]
           == vm_handle_critical_exit);
}

HXTEST(install_rolls_back_on_conflict) {
    /* Pre-register something at SYS_YIELD so install fails halfway
     * through. Verify that the handlers registered before the
     * failure are removed (rolled back). */
    VmEcallRouter r;
    vm_ecall_router_init(&r);

    /* Use any non-NULL handler for the conflict */
    HXREQUIRE(vm_ecall_register(&r, SYS_YIELD, vm_handle_self));

    /* Now install should fail */
    HXREQUIRE(!vm_ecall_install_cpu_handlers(&r));

    /* The handlers registered before SYS_YIELD (EXIT, SELF) should
     * have been removed by the rollback */
    HXREQUIRE(r.linux_slots[SYS_EXIT] == NULL);
    HXREQUIRE(r.vm_slots[SYS_SELF - VM_ECALL_VM_RANGE_START] == NULL);

    /* The pre-existing conflict handler should remain */
    HXREQUIRE(r.vm_slots[SYS_YIELD - VM_ECALL_VM_RANGE_START]
           == vm_handle_self);
}

HXTEST(install_null_safe) {
    HXREQUIRE(!vm_ecall_install_cpu_handlers(NULL));
}

/* ============================================================
 *  End-to-end: install + dispatch via router
 * ============================================================ */

HXTEST(end_to_end_exit) {
    VmEcallRouter r;
    vm_ecall_router_init(&r);
    vm_ecall_install_cpu_handlers(&r);

    VmCpu cpu;
    vm_init(&cpu, 0);
    cpu.regs[VM_REG_A7] = SYS_EXIT;

    vm_ecall_dispatch(&r, &cpu, NULL);
    HXREQUIRE(cpu.halted);
}

HXTEST(end_to_end_self) {
    VmEcallRouter r;
    vm_ecall_router_init(&r);
    vm_ecall_install_cpu_handlers(&r);

    VmCpu cpu;
    vm_init(&cpu, 17);
    cpu.regs[VM_REG_A7] = SYS_SELF;

    vm_ecall_dispatch(&r, &cpu, NULL);
    HXREQUIRE_EQ_INT(17, (int)cpu.regs[VM_REG_A0]);
}

HXTEST(end_to_end_yield) {
    VmEcallRouter r;
    vm_ecall_router_init(&r);
    vm_ecall_install_cpu_handlers(&r);

    VmCpu cpu;
    vm_init(&cpu, 0);
    cpu.regs[VM_REG_A7] = SYS_YIELD;

    vm_ecall_dispatch(&r, &cpu, NULL);
    HXREQUIRE_EQ_INT(BLOCK_YIELDED, cpu.block_reason);
    HXREQUIRE_EQ_INT(0, (int)cpu.regs[VM_REG_A0]);
}

HXTEST(end_to_end_critical_cycle) {
    VmEcallRouter r;
    vm_ecall_router_init(&r);
    vm_ecall_install_cpu_handlers(&r);

    VmCpu cpu;
    vm_init(&cpu, 0);

    /* Enter */
    cpu.regs[VM_REG_A7] = SYS_CRITICAL_ENTER;
    vm_ecall_dispatch(&r, &cpu, NULL);
    HXREQUIRE_EQ_INT(0, (int)cpu.regs[VM_REG_A0]);
    HXREQUIRE(cpu.in_critical);

    /* Exit */
    cpu.regs[VM_REG_A7] = SYS_CRITICAL_EXIT;
    vm_ecall_dispatch(&r, &cpu, NULL);
    HXREQUIRE_EQ_INT(0, (int)cpu.regs[VM_REG_A0]);
    HXREQUIRE(!cpu.in_critical);
}

/* ============================================================
 *  End-to-end with the actual dispatcher: emit an ECALL
 *  instruction, run vm_step, see TRAP_ECALL, dispatch.
 * ============================================================ */

HXTEST(dispatcher_to_handler_pipeline) {
    /* Plant: ecall (a7=SYS_SELF=1024)
     * After vm_step returns VM_STEP_ECALL, dispatch the handler.
     * Verify a0 holds the vm_id. */
    VmEcallRouter r;
    vm_ecall_router_init(&r);
    vm_ecall_install_cpu_handlers(&r);

    static uint8_t code[] = { 0x73, 0x00, 0x00, 0x00 };   /* ECALL */
    VmCpu cpu;
    vm_init(&cpu, 99);
    cpu.regions[VM_REGION_CODE].base = code;
    cpu.regions[VM_REGION_CODE].length = sizeof(code);

    cpu.regs[VM_REG_A7] = SYS_SELF;

    uint32_t used = 0;
    VmStepResult result = vm_step(&cpu, 1, &used);
    HXREQUIRE_EQ_INT(VM_STEP_ECALL, result);
    /* PC advanced past the ecall */
    HXREQUIRE_EQ_INT(4, (int)cpu.pc);

    /* Now dispatch */
    vm_ecall_dispatch(&r, &cpu, NULL);
    HXREQUIRE_EQ_INT(99, (int)cpu.regs[VM_REG_A0]);
}

HXTEST(dispatcher_to_unregistered_returns_enosys) {
    /* ECALL with a7 = some unregistered number → -ENOSYS in a0 */
    VmEcallRouter r;
    vm_ecall_router_init(&r);
    /* Don't install anything */

    static uint8_t code[] = { 0x73, 0x00, 0x00, 0x00 };
    VmCpu cpu;
    vm_init(&cpu, 0);
    cpu.regions[VM_REGION_CODE].base = code;
    cpu.regions[VM_REGION_CODE].length = sizeof(code);
    cpu.regs[VM_REG_A7] = SYS_SELF;

    vm_step(&cpu, 1, NULL);
    vm_ecall_dispatch(&r, &cpu, NULL);
    HXREQUIRE_EQ_INT((int)(uint32_t)-VM_ENOSYS, (int)cpu.regs[VM_REG_A0]);
}

/* ============================================================
 *  Test runner
 * ============================================================ */

HXTESTS_MAIN()
