/* Tests for the interpreter's block cache (src/vm/vm_core.c): a budget
 * that ends inside a block, a trap inside one, writes to x0, the
 * retired count a CSR sees mid-block, and new code at an old address
 * after vm_code_changed. The instructions' own semantics are the other
 * vm_core suites'.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "vm_core_blocks"
#include "hxtests.h"
#include "vm/vm_core.h"

#include <stdint.h>
#include <string.h>

static uint32_t addi(uint32_t rd, uint32_t rs1, int32_t imm) {
    return (((uint32_t)imm & 0xFFFu) << 20) | (rs1 << 15) | (rd << 7) | 0x13u;
}
static uint32_t add(uint32_t rd, uint32_t rs1, uint32_t rs2) {
    return (rs2 << 20) | (rs1 << 15) | (rd << 7) | 0x33u;
}
static uint32_t lui(uint32_t rd, uint32_t imm) { return (imm & 0xFFFFF000u) | (rd << 7) | 0x37u; }
static uint32_t lw(uint32_t rd, uint32_t rs1, int32_t imm) {
    return (((uint32_t)imm & 0xFFFu) << 20) | (rs1 << 15) | (2u << 12) | (rd << 7) | 0x03u;
}
static uint32_t jal(uint32_t rd, int32_t off) {
    uint32_t u = (uint32_t)off;
    return (((u >> 20) & 1u) << 31) | (((u >> 1) & 0x3FFu) << 21) | (((u >> 11) & 1u) << 20) |
           (((u >> 12) & 0xFFu) << 12) | (rd << 7) | 0x6Fu;
}
static uint32_t csrrs(uint32_t rd, uint32_t csr) { return (csr << 20) | (2u << 12) | (rd << 7) | 0x73u; }
#define ECALL 0x00000073u

typedef struct {
    uint8_t code[128];
    VmCpu   cpu;
} Fx;

static void fx_init(Fx *f) {
    memset(f, 0, sizeof(*f));
    vm_init(&f->cpu, 0);
    f->cpu.regions[VM_REGION_CODE].base = f->code;
    f->cpu.regions[VM_REGION_CODE].length = sizeof(f->code);
    f->cpu.regions[VM_REGION_CODE].writable = false;
}

static void put(Fx *f, uint32_t at, uint32_t insn) { memcpy(&f->code[at], &insn, 4); }

static void prog(Fx *f, const uint32_t *insns, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) put(f, 4 * i, insns[i]);
}

HXTEST(budget_ends_inside_a_block) {
    Fx f;
    fx_init(&f);
    const uint32_t p[] = { addi(1, 1, 1), addi(1, 1, 1), addi(1, 1, 1), addi(1, 1, 1),
                           addi(1, 1, 1), jal(0, 0) };
    prog(&f, p, 6);
    uint32_t steps = 0;
    HXREQUIRE_EQ_INT(VM_STEP_QUANTUM_EXPIRED, vm_step(&f.cpu, 3, &steps));
    HXREQUIRE_EQ_INT(3, (int)steps);
    HXREQUIRE_EQ_INT(3, (int)f.cpu.regs[1]);
    HXREQUIRE_EQ_INT(12, (int)f.cpu.pc);
    HXREQUIRE_EQ_INT(VM_STEP_QUANTUM_EXPIRED, vm_step(&f.cpu, 1, &steps));
    HXREQUIRE_EQ_INT(1, (int)steps);
    HXREQUIRE_EQ_INT(16, (int)f.cpu.pc);
    HXREQUIRE_EQ_INT(VM_STEP_QUANTUM_EXPIRED, vm_step(&f.cpu, 10, &steps));
    HXREQUIRE_EQ_INT(10, (int)steps);
    HXREQUIRE_EQ_INT(5, (int)f.cpu.regs[1]);
    HXREQUIRE_EQ_INT(20, (int)f.cpu.pc);
    HXREQUIRE_EQ_INT(14, (int)f.cpu.instructions_retired);
}

HXTEST(budget_exact_around_a_loop) {
    Fx f;
    fx_init(&f);
    const uint32_t p[] = { addi(1, 1, 1), addi(2, 2, 1), jal(0, -8) };
    prog(&f, p, 3);
    uint32_t steps = 0;
    HXREQUIRE_EQ_INT(VM_STEP_QUANTUM_EXPIRED, vm_step(&f.cpu, 1000, &steps));
    HXREQUIRE_EQ_INT(1000, (int)steps);           /* 333 loops and one ADDI */
    HXREQUIRE_EQ_INT(334, (int)f.cpu.regs[1]);
    HXREQUIRE_EQ_INT(333, (int)f.cpu.regs[2]);
    HXREQUIRE_EQ_INT(4, (int)f.cpu.pc);
}

HXTEST(trap_inside_a_block_retires_those_before) {
    Fx f;
    fx_init(&f);
    /* x3 = 0x40000000: RODATA, which this VM doesn't have */
    const uint32_t p[] = { addi(1, 1, 1), addi(1, 1, 1), lui(3, 0x40000000u), lw(2, 3, 0),
                           addi(1, 1, 1), jal(0, 0) };
    prog(&f, p, 6);
    uint32_t steps = 0;
    HXREQUIRE_EQ_INT(VM_STEP_TRAPPED, vm_step(&f.cpu, 100, &steps));
    HXREQUIRE_EQ_INT(3, (int)steps);
    HXREQUIRE_EQ_INT(3, (int)f.cpu.instructions_retired);
    HXREQUIRE_EQ_INT(TRAP_LOAD_FAULT, f.cpu.trap_cause);
    HXREQUIRE_EQ_INT(12, (int)f.cpu.pc);
    HXREQUIRE_EQ_INT(12, (int)f.cpu.trap_pc);
    HXREQUIRE_EQ_INT(2, (int)f.cpu.regs[1]);
}

HXTEST(ecall_ends_a_block_unretired) {
    Fx f;
    fx_init(&f);
    const uint32_t p[] = { addi(1, 1, 1), addi(1, 1, 1), ECALL, addi(1, 1, 1) };
    prog(&f, p, 4);
    uint32_t steps = 0;
    HXREQUIRE_EQ_INT(VM_STEP_ECALL, vm_step(&f.cpu, 100, &steps));
    HXREQUIRE_EQ_INT(2, (int)steps);
    HXREQUIRE_EQ_INT(12, (int)f.cpu.pc);          /* past the ECALL, where its handler returns */
}

HXTEST(writes_to_x0_are_dropped) {
    Fx f;
    fx_init(&f);
    const uint32_t p[] = { addi(0, 0, 5), jal(0, 4), add(1, 0, 0), addi(2, 0, 7), jal(0, 0) };
    prog(&f, p, 5);
    f.cpu.regs[1] = 99;
    uint32_t steps = 0;
    vm_step(&f.cpu, 4, &steps);
    HXREQUIRE_EQ_INT(0, (int)f.cpu.regs[0]);
    HXREQUIRE_EQ_INT(0, (int)f.cpu.regs[1]);      /* x0 + x0 */
    HXREQUIRE_EQ_INT(7, (int)f.cpu.regs[2]);
    HXREQUIRE_EQ_INT(16, (int)f.cpu.pc);
}

HXTEST(csr_sees_the_count_inside_a_block) {
    Fx f;
    fx_init(&f);
    const uint32_t p[] = { addi(1, 1, 1), addi(1, 1, 1), csrrs(5, 0xC02u), jal(0, 0) };
    prog(&f, p, 4);
    uint32_t steps = 0;
    vm_step(&f.cpu, 3, &steps);
    HXREQUIRE_EQ_INT(3, (int)steps);
    HXREQUIRE_EQ_INT(2, (int)f.cpu.regs[5]);      /* instret: the two before it */
}

HXTEST(new_code_at_the_same_address_after_vm_code_changed) {
    Fx f;
    fx_init(&f);
    put(&f, 0, addi(1, 1, 1));
    put(&f, 4, jal(0, 0));
    uint32_t steps = 0;
    vm_step(&f.cpu, 2, &steps);
    HXREQUIRE_EQ_INT(1, (int)f.cpu.regs[1]);

    /* The same first halfword (only the immediate differs), so only
     * vm_code_changed tells the cache. */
    put(&f, 0, addi(1, 1, 7));
    vm_code_changed();
    f.cpu.pc = 0;
    vm_step(&f.cpu, 2, &steps);
    HXREQUIRE_EQ_INT(8, (int)f.cpu.regs[1]);
}

HXTEST(code_outside_the_code_region_runs) {
    Fx f;
    fx_init(&f);
    uint8_t data[64];
    memset(data, 0, sizeof data);
    uint32_t i0 = addi(1, 1, 3), i1 = jal(0, 0);
    memcpy(&data[0], &i0, 4);
    memcpy(&data[4], &i1, 4);
    f.cpu.regions[VM_REGION_DATA].base = data;
    f.cpu.regions[VM_REGION_DATA].length = sizeof data;
    f.cpu.regions[VM_REGION_DATA].writable = true;
    f.cpu.pc = 0x80000000u;
    uint32_t steps = 0;
    HXREQUIRE_EQ_INT(VM_STEP_QUANTUM_EXPIRED, vm_step(&f.cpu, 5, &steps));
    HXREQUIRE_EQ_INT(5, (int)steps);
    HXREQUIRE_EQ_INT(3, (int)f.cpu.regs[1]);
    HXREQUIRE_EQ_INT(0x80000004u, f.cpu.pc);
}

HXTESTS_MAIN()
