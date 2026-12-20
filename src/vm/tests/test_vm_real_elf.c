/* Integration test: load and run a real ELF produced by
 * riscv64-unknown-elf-gcc with -march=rv32imc.
 *
 * The ELF is loaded as binary data at build time via objcopy
 * (the .elf is built by examples/01_hello/build.sh). For this test we read it
 * from disk at run time, since the test build doesn't have
 * a Makefile yet — we just keep the .elf checked in.
 *
 * The hello.elf is:
 *   li   a0, 0
 *   li   a7, 93        ; SYS_EXIT
 *   ecall
 *
 * Expected behavior: load succeeds, run terminates with VM
 * halted, all instructions retired correctly.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "vm_real_elf"
#include "hxtests.h"
#include "vm/vm_system.h"

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define SHARED_BYTES  (64 * 1024)
#define LOCAL_BYTES   (256 * 1024)

static uint8_t g_shared_storage[SHARED_BYTES];
static uint8_t g_local_storage[LOCAL_BYTES];

static int load_file(const char *path, uint8_t **out_buf, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 0) { fclose(f); return -1; }

    uint8_t *buf = (uint8_t *)malloc((size_t)size);
    if (!buf) { fclose(f); return -1; }

    size_t n = fread(buf, 1, (size_t)size, f);
    fclose(f);
    if (n != (size_t)size) { free(buf); return -1; }

    *out_buf = buf;
    *out_size = (size_t)size;
    return 0;
}

HXTEST(hello_elf_runs_and_exits) {
    /* Path is relative to where the test binary is run from. */
    uint8_t *elf = NULL;
    size_t elf_size = 0;
    if (load_file("examples/01_hello/build/guest_minimal.elf", &elf, &elf_size) != 0) {
        hxtests_skip("examples/01_hello/build/ not built: run examples/01_hello/build.sh (needs a RISC-V gcc)");
    }

    VmSystem sys;
    VmSystemConfig cfg = {
        .shared_storage = g_shared_storage,
        .shared_storage_size = SHARED_BYTES,
        .local_storage = g_local_storage,
        .local_storage_size = LOCAL_BYTES,
        .max_vms = 2,
        .spawn_data_kb = 16,
        .baseline_quantum = 100,
    };
    HXREQUIRE(vm_system_init(&sys, &cfg));

    VmLoadVmResult lr = vm_system_load_vm(&sys, elf, elf_size,
                                           /*data_region=*/4096,
                                           VM_BACKING_COPY_RAM,
                                           VM_BACKING_COPY_RAM);
    if (lr.code != VM_SYS_OK) {
        printf("    [load failed: code=%d, load_result=%d]\n",
               lr.code, lr.load_result);
    }
    HXREQUIRE_EQ_INT(VM_SYS_OK, lr.code);

    /* Run until halt. The program is 3 instructions: li, li, ecall.
     * SYS_EXIT halts the VM. */
    bool done = vm_system_run(&sys, 100);
    HXREQUIRE(done);

    VmCpu *cpu = vm_sched_get(sys.sched, (uint16_t)lr.assigned_vm_id);
    HXREQUIRE(cpu != NULL);
    HXREQUIRE(cpu->halted);
    /* Two ALU instructions retired before the ECALL. ECALL itself
     * doesn't count as retired (it traps out of the dispatch loop). */
    HXREQUIRE_EQ_INT(2, (int)cpu->instructions_retired);
    /* a7 should hold 93 (SYS_EXIT) — the guest set it just before
     * the ecall. */
    HXREQUIRE_EQ_INT(93, (int)cpu->regs[VM_REG_A7]);
    /* a0 was 0 (the exit code) when ecall was issued. SYS_EXIT
     * handler doesn't write a0 (only sets halted), so it remains 0. */
    HXREQUIRE_EQ_INT(0, (int)cpu->regs[VM_REG_A0]);

    vm_system_destroy(&sys);
    free(elf);
}

HXTEST(hello2_factorial_runs) {
    /* Loads hello2.elf — a program that calls factorial(5) (which
     * the compiler constant-folds to 120) and exits with that
     * value. Exercises:
     *   - non-zero entry point (entry = 0x6, not 0x0)
     *   - function call via jal (uses ra register)
     *   - stack push/pop (uses sp)
     *
     * The compiler's optimizer reduced factorial(5) to a constant,
     * but the call/return sequence and stack frame are still
     * emitted, which is what we want to exercise. */
    uint8_t *elf = NULL;
    size_t elf_size = 0;
    if (load_file("examples/01_hello/build/guest_factorial.elf", &elf, &elf_size) != 0) {
        hxtests_skip("examples/01_hello/build/ not built: run examples/01_hello/build.sh (needs a RISC-V gcc)");
    }

    VmSystem sys;
    VmSystemConfig cfg = {
        .shared_storage = g_shared_storage,
        .shared_storage_size = SHARED_BYTES,
        .local_storage = g_local_storage,
        .local_storage_size = LOCAL_BYTES,
        .max_vms = 2,
        .spawn_data_kb = 16,
        .baseline_quantum = 100,
    };
    HXREQUIRE(vm_system_init(&sys, &cfg));

    VmLoadVmResult lr = vm_system_load_vm(&sys, elf, elf_size,
                                           /*data_region=*/4096,
                                           VM_BACKING_COPY_RAM,
                                           VM_BACKING_COPY_RAM);
    if (lr.code != VM_SYS_OK) {
        printf("    [load failed: code=%d, load_result=%d]\n",
               lr.code, lr.load_result);
    }
    HXREQUIRE_EQ_INT(VM_SYS_OK, lr.code);

    bool done = vm_system_run(&sys, 200);
    HXREQUIRE(done);

    VmCpu *cpu = vm_sched_get(sys.sched, (uint16_t)lr.assigned_vm_id);
    HXREQUIRE(cpu != NULL);
    HXREQUIRE(cpu->halted);
    /* a0 = 120 = factorial(5) — the exit code we passed.
     * SYS_EXIT doesn't write a0, so it holds the value the guest
     * set just before the ecall. */
    HXREQUIRE_EQ_INT(120, (int)cpu->regs[VM_REG_A0]);

    vm_system_destroy(&sys);
    free(elf);
}

HXTEST(hello3_sum_of_squares_runs) {
    /* hello3.elf computes sum of squares 1..10 = 385 in a real
     * loop (volatile prevents constant-folding), exercising:
     *   - RV32M's mul instruction
     *   - Branches, loads/stores, compressed jumps
     *   - sp-relative load/store with non-trivial frame */
    uint8_t *elf = NULL;
    size_t elf_size = 0;
    if (load_file("examples/01_hello/build/guest_squares.elf", &elf, &elf_size) != 0) {
        hxtests_skip("examples/01_hello/build/ not built: run examples/01_hello/build.sh (needs a RISC-V gcc)");
    }

    VmSystem sys;
    VmSystemConfig cfg = {
        .shared_storage = g_shared_storage,
        .shared_storage_size = SHARED_BYTES,
        .local_storage = g_local_storage,
        .local_storage_size = LOCAL_BYTES,
        .max_vms = 2,
        .spawn_data_kb = 16,
        .baseline_quantum = 1000,
    };
    HXREQUIRE(vm_system_init(&sys, &cfg));

    VmLoadVmResult lr = vm_system_load_vm(&sys, elf, elf_size,
                                           /*data_region=*/4096,
                                           VM_BACKING_COPY_RAM,
                                           VM_BACKING_COPY_RAM);
    if (lr.code != VM_SYS_OK) {
        printf("    [load failed: code=%d, load_result=%d]\n",
               lr.code, lr.load_result);
    }
    HXREQUIRE_EQ_INT(VM_SYS_OK, lr.code);

    bool done = vm_system_run(&sys, 500);
    HXREQUIRE(done);

    VmCpu *cpu = vm_sched_get(sys.sched, (uint16_t)lr.assigned_vm_id);
    HXREQUIRE(cpu != NULL);
    HXREQUIRE(cpu->halted);
    /* a0 = 385 = sum of i*i for i=1..10 */
    HXREQUIRE_EQ_INT(385, (int)cpu->regs[VM_REG_A0]);

    vm_system_destroy(&sys);
    free(elf);
}

/* Round V.6 lifecycle: the multi-session TCP host detects that a
 * session ended — and thus that its port can accept a reconnection —
 * by checking whether the shell's VM is still registered:
 * vm_sched_get(sched, vm_id) == NULL means it exited.
 *
 * That only works if stepping the system to halt actually UNLOADS
 * the halted VM (vs leaving it parked as halted). vm_system_step
 * runs the reap, which unloads any halted VM. This test pins that
 * contract: after stepping a top-level VM to exit, vm_sched_get
 * returns NULL for its id. If this regressed, reconnection would
 * silently break (the slot would never reopen). */
HXTEST(stepped_halt_unloads_vm) {
    uint8_t *elf = NULL;
    size_t elf_size = 0;
    if (load_file("examples/01_hello/build/guest_minimal.elf",
                  &elf, &elf_size) != 0) {
        hxtests_skip("examples/01_hello/build/ not built: run examples/01_hello/build.sh (needs a RISC-V gcc)");
    }

    VmSystem sys;
    VmSystemConfig cfg = {
        .shared_storage = g_shared_storage,
        .shared_storage_size = SHARED_BYTES,
        .local_storage = g_local_storage,
        .local_storage_size = LOCAL_BYTES,
        .max_vms = 2,
        .spawn_data_kb = 16,
        .baseline_quantum = 100,
    };
    HXREQUIRE(vm_system_init(&sys, &cfg));

    VmLoadVmResult lr = vm_system_load_vm(&sys, elf, elf_size, 4096,
                                          VM_BACKING_COPY_RAM,
                                          VM_BACKING_COPY_RAM);
    HXREQUIRE_EQ_INT(VM_SYS_OK, lr.code);
    uint16_t id = (uint16_t)lr.assigned_vm_id;

    /* Right after load it's registered. */
    HXREQUIRE(vm_sched_get(sys.sched, id) != NULL);

    /* Step like the host loop does, until the reap unloads it (or a
     * sane cap). guest_minimal is li/li/ecall(SYS_EXIT). */
    int guard = 1000;
    while (vm_sched_get(sys.sched, id) != NULL && guard-- > 0) {
        vm_system_step(&sys);
    }
    HXREQUIRE(guard > 0);   /* it did get unloaded */

    /* THE CONTRACT: a halted top-level VM is gone from the scheduler.
     * This is exactly the signal the host uses to reopen the port. */
    HXREQUIRE(vm_sched_get(sys.sched, id) == NULL);

    vm_system_destroy(&sys);
    free(elf);
}

HXTESTS_MAIN()
