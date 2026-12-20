/* Tests for vm_core (chunk 1: memory access + step skeleton).
 *
 * Instruction-semantics tests are added in subsequent chunks
 * as RV32I / RV32M / RVC support comes online. These tests
 * cover only the plumbing: region translation, fetch path,
 * step-loop control flow.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "vm_core"
#include "hxtests.h"
#include "vm/vm_core.h"

#include <stdint.h>
#include <string.h>
#include <stdio.h>

/* ============================================================
 *  Test fixtures
 *
 *  set_up_cpu_with_regions: helper that hands the cpu four
 *  caller-owned region buffers. We use static buffers per test
 *  to keep things simple. */

/* ============================================================
 *  Lifecycle
 * ============================================================ */

HXTEST(init_clears_state) {
    VmCpu cpu;
    /* Pre-fill with garbage to confirm init clears it. */
    memset(&cpu, 0xAB, sizeof(cpu));
    vm_init(&cpu, 7);

    HXREQUIRE_EQ_INT(7, cpu.vm_id);
    HXREQUIRE_EQ_INT(0, (int)cpu.pc);
    HXREQUIRE_EQ_INT(0, (int)cpu.regs[0]);
    HXREQUIRE_EQ_INT(0, (int)cpu.regs[1]);
    HXREQUIRE_EQ_INT(0, (int)cpu.regs[31]);
    HXREQUIRE_EQ_INT(TRAP_NONE, cpu.trap_cause);
    HXREQUIRE(!cpu.halted);
    HXREQUIRE(!cpu.in_critical);
    HXREQUIRE_EQ_INT(BLOCK_NONE, cpu.block_reason);
    HXREQUIRE_EQ_INT(0, (int)cpu.instructions_retired);
}

HXTEST(reset_preserves_regions_and_id) {
    VmCpu cpu;
    uint8_t code_buf[16] = {0};
    vm_init(&cpu, 3);

    /* Pretend a loader set up regions and ran some instructions. */
    cpu.regions[VM_REGION_CODE].base = code_buf;
    cpu.regions[VM_REGION_CODE].length = sizeof(code_buf);
    cpu.regions[VM_REGION_CODE].writable = false;
    cpu.pc = 0x100;
    cpu.regs[1] = 0xDEADBEEF;
    cpu.instructions_retired = 42;

    vm_reset(&cpu);

    /* Regions and identity survive */
    HXREQUIRE((const void *)(code_buf) == (const void *)(cpu.regions[VM_REGION_CODE].base));
    HXREQUIRE_EQ_INT(16, (int)cpu.regions[VM_REGION_CODE].length);
    HXREQUIRE_EQ_INT(3, cpu.vm_id);

    /* Architectural state is wiped */
    HXREQUIRE_EQ_INT(0, (int)cpu.pc);
    HXREQUIRE_EQ_INT(0, (int)cpu.regs[1]);
    HXREQUIRE_EQ_INT(0, (int)cpu.instructions_retired);
}

/* ============================================================
 *  Region translation
 * ============================================================ */

HXTEST(translate_read_valid) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    uint8_t buf[16] = {0xAA, 0xBB, 0xCC, 0xDD};
    cpu.regions[VM_REGION_CODE].base = buf;
    cpu.regions[VM_REGION_CODE].length = 16;

    const void *p = vm_translate_read(&cpu, 0x00000000, 4);
    HXREQUIRE((p) != NULL);
    HXREQUIRE((const void *)(buf) == (const void *)(p));
    HXREQUIRE_EQ_INT(TRAP_NONE, cpu.trap_cause);
}

HXTEST(translate_read_offset) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    uint8_t buf[16];
    for (int i = 0; i < 16; i++) buf[i] = (uint8_t)i;
    cpu.regions[VM_REGION_DATA].base = buf;
    cpu.regions[VM_REGION_DATA].length = 16;

    /* Read 4 bytes starting at offset 8 in region 2. */
    const uint8_t *p = vm_translate_read(&cpu, 0x80000000u + 8, 4);
    HXREQUIRE((p) != NULL);
    HXREQUIRE_EQ_INT(8, p[0]);
    HXREQUIRE_EQ_INT(11, p[3]);
}

HXTEST(translate_read_out_of_bounds) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    uint8_t buf[16];
    cpu.regions[VM_REGION_DATA].base = buf;
    cpu.regions[VM_REGION_DATA].length = 16;

    /* 4-byte read starting at offset 14 would extend past 16 */
    const void *p = vm_translate_read(&cpu, 0x80000000u + 14, 4);
    HXREQUIRE((p) == NULL);
    HXREQUIRE_EQ_INT(TRAP_LOAD_FAULT, cpu.trap_cause);
    HXREQUIRE_EQ_INT((int)(0x80000000u + 14), (int)cpu.trap_addr);
}

HXTEST(translate_read_empty_region) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    /* SHARED region intentionally not populated. */
    const void *p = vm_translate_read(&cpu, 0xC0000000u, 1);
    HXREQUIRE((p) == NULL);
    HXREQUIRE_EQ_INT(TRAP_LOAD_FAULT, cpu.trap_cause);
}

HXTEST(translate_write_readonly_traps) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    uint8_t buf[16] = {0};
    cpu.regions[VM_REGION_CODE].base = buf;
    cpu.regions[VM_REGION_CODE].length = 16;
    cpu.regions[VM_REGION_CODE].writable = false;

    void *p = vm_translate_write(&cpu, 0x00000000, 4);
    HXREQUIRE((p) == NULL);
    HXREQUIRE_EQ_INT(TRAP_STORE_RO, cpu.trap_cause);
}

HXTEST(translate_write_writable_ok) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    uint8_t buf[16] = {0};
    cpu.regions[VM_REGION_DATA].base = buf;
    cpu.regions[VM_REGION_DATA].length = 16;
    cpu.regions[VM_REGION_DATA].writable = true;

    void *p = vm_translate_write(&cpu, 0x80000000u, 4);
    HXREQUIRE((p) != NULL);
    HXREQUIRE_EQ_INT(TRAP_NONE, cpu.trap_cause);
}

/* ============================================================
 *  vm_read_u32 / vm_write_u32
 * ============================================================ */

HXTEST(read_u32) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    /* Little-endian: bytes 0x44 0x33 0x22 0x11 == 0x11223344 */
    uint8_t buf[16] = {0x44, 0x33, 0x22, 0x11};
    cpu.regions[VM_REGION_DATA].base = buf;
    cpu.regions[VM_REGION_DATA].length = 16;

    uint32_t v = vm_read_u32(&cpu, 0x80000000u);
    HXREQUIRE_EQ_INT((int)0x11223344, (int)v);
    HXREQUIRE_EQ_INT(TRAP_NONE, cpu.trap_cause);
}

HXTEST(read_u32_misaligned_traps) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    uint8_t buf[16] = {0};
    cpu.regions[VM_REGION_DATA].base = buf;
    cpu.regions[VM_REGION_DATA].length = 16;

    vm_read_u32(&cpu, 0x80000001u);
    HXREQUIRE_EQ_INT(TRAP_LOAD_MISALIGNED, cpu.trap_cause);
}

HXTEST(write_u32) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    uint8_t buf[16] = {0};
    cpu.regions[VM_REGION_DATA].base = buf;
    cpu.regions[VM_REGION_DATA].length = 16;
    cpu.regions[VM_REGION_DATA].writable = true;

    HXREQUIRE(vm_write_u32(&cpu, 0x80000000u + 4, 0xCAFEBABEu));
    /* Little-endian bytes: 0xBE 0xBA 0xFE 0xCA */
    HXREQUIRE_EQ_INT(0xBE, buf[4]);
    HXREQUIRE_EQ_INT(0xBA, buf[5]);
    HXREQUIRE_EQ_INT(0xFE, buf[6]);
    HXREQUIRE_EQ_INT(0xCA, buf[7]);
}

HXTEST(write_u32_to_readonly_traps) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    uint8_t buf[16] = {0};
    cpu.regions[VM_REGION_CODE].base = buf;
    cpu.regions[VM_REGION_CODE].length = 16;
    cpu.regions[VM_REGION_CODE].writable = false;

    HXREQUIRE(!vm_write_u32(&cpu, 0x00000000, 0xDEADBEEF));
    HXREQUIRE_EQ_INT(TRAP_STORE_RO, cpu.trap_cause);
}

/* ============================================================
 *  vm_copy_*_guest
 * ============================================================ */

HXTEST(copy_from_guest) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    uint8_t buf[16] = {0xDE, 0xAD, 0xBE, 0xEF, 0xCA, 0xFE};
    cpu.regions[VM_REGION_DATA].base = buf;
    cpu.regions[VM_REGION_DATA].length = 16;

    uint8_t out[4] = {0};
    HXREQUIRE(vm_copy_from_guest(&cpu, out, 0x80000000u, 4));
    HXREQUIRE_EQ_INT(0xDE, out[0]);
    HXREQUIRE_EQ_INT(0xAD, out[1]);
    HXREQUIRE_EQ_INT(0xBE, out[2]);
    HXREQUIRE_EQ_INT(0xEF, out[3]);
}

HXTEST(copy_to_guest) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    uint8_t buf[16] = {0};
    cpu.regions[VM_REGION_DATA].base = buf;
    cpu.regions[VM_REGION_DATA].length = 16;
    cpu.regions[VM_REGION_DATA].writable = true;

    const uint8_t in[4] = {0x11, 0x22, 0x33, 0x44};
    HXREQUIRE(vm_copy_to_guest(&cpu, 0x80000000u + 8, in, 4));
    HXREQUIRE_EQ_INT(0x11, buf[8]);
    HXREQUIRE_EQ_INT(0x22, buf[9]);
    HXREQUIRE_EQ_INT(0x33, buf[10]);
    HXREQUIRE_EQ_INT(0x44, buf[11]);
}

/* ============================================================
 *  vm_step — structural behavior (no instructions yet)
 * ============================================================ */

HXTEST(step_halted_returns_immediately) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    cpu.halted = true;
    uint32_t used = 99;
    HXREQUIRE_EQ_INT(VM_STEP_HALTED, vm_step(&cpu, 1000, &used));
    HXREQUIRE_EQ_INT(0, (int)used);
}

HXTEST(step_zero_budget) {
    /* Budget of 0 should return immediately with no work done. */
    VmCpu cpu;
    vm_init(&cpu, 0);
    /* Even with no code populated, budget=0 means we don't fetch. */
    uint32_t used = 99;
    HXREQUIRE_EQ_INT(VM_STEP_QUANTUM_EXPIRED, vm_step(&cpu, 0, &used));
    HXREQUIRE_EQ_INT(0, (int)used);
}

HXTEST(step_traps_on_illegal_instr) {
    /* Plant an instruction with an opcode that's not in our
     * decode table. 0x0000007F has opcode bits 7'b1111111 which
     * is currently unassigned in RV32IMC. */
    VmCpu cpu;
    vm_init(&cpu, 0);
    static uint8_t code[] = { 0x7F, 0x00, 0x00, 0x00 };
    cpu.regions[VM_REGION_CODE].base = code;
    cpu.regions[VM_REGION_CODE].length = sizeof(code);
    cpu.pc = 0;

    uint32_t used = 0;
    VmStepResult r = vm_step(&cpu, 10, &used);
    HXREQUIRE_EQ_INT(VM_STEP_TRAPPED, r);
    HXREQUIRE_EQ_INT(TRAP_ILLEGAL_INSTR, cpu.trap_cause);
    HXREQUIRE_EQ_INT(0, (int)cpu.trap_pc);
    HXREQUIRE_EQ_INT(0x0000007F, (int)cpu.trap_insn);
    HXREQUIRE_EQ_INT(0, (int)used);
    HXREQUIRE_EQ_INT(1, (int)cpu.trap_count);
}

HXTEST(step_traps_on_bad_pc_fetch) {
    /* PC points at an address with no backing region. */
    VmCpu cpu;
    vm_init(&cpu, 0);
    /* Don't populate any region. PC defaults to 0 in region 0
     * which has length 0 — fetch should fail with
     * TRAP_INSTR_FETCH_FAULT. */
    uint32_t used = 0;
    VmStepResult r = vm_step(&cpu, 10, &used);
    HXREQUIRE_EQ_INT(VM_STEP_TRAPPED, r);
    HXREQUIRE_EQ_INT(TRAP_INSTR_FETCH_FAULT, cpu.trap_cause);
}

HXTEST(step_traps_on_misaligned_pc) {
    VmCpu cpu;
    vm_init(&cpu, 0);
    uint8_t code[8] = {0};
    cpu.regions[VM_REGION_CODE].base = code;
    cpu.regions[VM_REGION_CODE].length = sizeof(code);
    cpu.pc = 1;   /* odd byte */

    uint32_t used = 0;
    VmStepResult r = vm_step(&cpu, 10, &used);
    HXREQUIRE_EQ_INT(VM_STEP_TRAPPED, r);
    HXREQUIRE_EQ_INT(TRAP_INSTR_MISALIGNED, cpu.trap_cause);
}

HXTEST(step_fetch_distinguishes_16_vs_32) {
    /* This is a fetch-path test: confirm the fetcher reads either
     * 2 or 4 bytes depending on the low 2 bits.
     *
     * A 32-bit instruction has low 2 bits == 0b11; everything else
     * is compressed. We use trap_insn — the dispatcher stores the
     * raw instruction bits into trap_insn when it traps as illegal.
     *
     * Plant a reserved compressed encoding (quadrant 0 with funct3=7,
     * which is C.SD on RV64C but reserved on RV32C). The dispatcher
     * should fetch only 2 bytes and trap with trap_insn holding the
     * 16-bit value zero-extended. */
    VmCpu cpu;
    vm_init(&cpu, 0);
    /* funct3=7, quadrant=0 → 0xE000. Reserved on RV32C. */
    static uint8_t code[] = { 0x00, 0xE0 };
    cpu.regions[VM_REGION_CODE].base = code;
    cpu.regions[VM_REGION_CODE].length = sizeof(code);
    cpu.pc = 0;

    uint32_t used = 0;
    vm_step(&cpu, 10, &used);
    HXREQUIRE_EQ_INT(TRAP_ILLEGAL_INSTR, cpu.trap_cause);
    /* trap_insn should carry just the 16-bit value, zero-extended */
    HXREQUIRE_EQ_INT(0x0000E000, (int)cpu.trap_insn);
}

/* ============================================================
 *  Test runner
 * ============================================================ */

HXTESTS_MAIN()
