/* Tests for RV32I system instructions:
 *   FENCE/FENCE.I
 *   ECALL
 *   EBREAK
 *   CSRRW, CSRRS, CSRRC (register-source variants)
 *   CSRRWI, CSRRSI, CSRRCI (immediate-source variants)
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "vm_core_system"
#include "hxtests.h"
#include "vm/vm_core.h"

#include <stdint.h>
#include <string.h>
#include <stdio.h>

/* ============================================================
 *  Encoding helpers
 * ============================================================ */

static uint32_t enc_i_raw(uint32_t imm12, uint32_t rs1,
                          uint32_t funct3, uint32_t rd, uint32_t opcode) {
    return ((imm12 & 0xFFFu) << 20) | (rs1 << 15) |
           (funct3 << 12) | (rd << 7) | opcode;
}

/* Specific encodings */
static uint32_t enc_ecall(void)  { return 0x00000073u; }
static uint32_t enc_ebreak(void) { return 0x00100073u; }
static uint32_t enc_fence(void)  { return 0x0000000Fu; }   /* nop fence */
static uint32_t enc_fence_i(void){ return 0x0000100Fu; }   /* funct3 = 1 */

static uint32_t enc_csr(uint32_t csr, uint32_t rs1_or_imm,
                        uint32_t funct3, uint32_t rd) {
    return enc_i_raw(csr, rs1_or_imm, funct3, rd, 0x73);
}

/* ============================================================
 *  Fixture
 * ============================================================ */

typedef struct {
    uint8_t code[64];
    VmCpu   cpu;
} SysFixture;

static void fixture_init(SysFixture *f) {
    memset(f, 0, sizeof(*f));
    vm_init(&f->cpu, 7);   /* non-zero vm_id so we can test mhartid */
    f->cpu.regions[VM_REGION_CODE].base = f->code;
    f->cpu.regions[VM_REGION_CODE].length = sizeof(f->code);
    f->cpu.regions[VM_REGION_CODE].writable = false;
    f->cpu.pc = 0;
}

static void plant_at(SysFixture *f, uint32_t offset, uint32_t insn) {
    f->code[offset + 0] = (uint8_t)(insn & 0xFF);
    f->code[offset + 1] = (uint8_t)((insn >> 8) & 0xFF);
    f->code[offset + 2] = (uint8_t)((insn >> 16) & 0xFF);
    f->code[offset + 3] = (uint8_t)((insn >> 24) & 0xFF);
}

static void plant(SysFixture *f, uint32_t insn) {
    plant_at(f, f->cpu.pc, insn);
}

static int run_one(SysFixture *f) {
    uint32_t used = 0;
    VmStepResult r = vm_step(&f->cpu, 1, &used);
    return (r == VM_STEP_QUANTUM_EXPIRED && used == 1) ? 1 : 0;
}

/* ============================================================
 *  FENCE / FENCE.I
 * ============================================================ */

HXTEST(fence_is_nop) {
    SysFixture f;
    fixture_init(&f);
    plant(&f, enc_fence());
    HXREQUIRE(run_one(&f));
    HXREQUIRE_EQ_INT(4, (int)f.cpu.pc);
}

HXTEST(fence_i_is_nop) {
    SysFixture f;
    fixture_init(&f);
    plant(&f, enc_fence_i());
    HXREQUIRE(run_one(&f));
    HXREQUIRE_EQ_INT(4, (int)f.cpu.pc);
}

HXTEST(fence_invalid_funct3_traps) {
    SysFixture f;
    fixture_init(&f);
    /* funct3 = 2 is not a valid FENCE variant */
    plant(&f, 0x0000200Fu);

    uint32_t used = 0;
    VmStepResult r = vm_step(&f.cpu, 1, &used);
    HXREQUIRE_EQ_INT(VM_STEP_TRAPPED, r);
    HXREQUIRE_EQ_INT(TRAP_ILLEGAL_INSTR, f.cpu.trap_cause);
}

/* ============================================================
 *  ECALL
 * ============================================================ */

HXTEST(ecall_returns_step_ecall) {
    SysFixture f;
    fixture_init(&f);
    plant(&f, enc_ecall());

    uint32_t used = 0;
    VmStepResult r = vm_step(&f.cpu, 5, &used);
    HXREQUIRE_EQ_INT(VM_STEP_ECALL, r);
    HXREQUIRE_EQ_INT(TRAP_ECALL, f.cpu.trap_cause);
}

HXTEST(ecall_advances_pc) {
    /* Per the header contract, ecall returns with PC already
     * advanced past the ecall instruction. */
    SysFixture f;
    fixture_init(&f);
    plant(&f, enc_ecall());

    vm_step(&f.cpu, 5, NULL);
    HXREQUIRE_EQ_INT(4, (int)f.cpu.pc);
    /* trap_pc points at the ecall itself for diagnostics. */
    HXREQUIRE_EQ_INT(0, (int)f.cpu.trap_pc);
}

HXTEST(ecall_bumps_ecall_count_not_trap_count) {
    SysFixture f;
    fixture_init(&f);
    plant(&f, enc_ecall());

    vm_step(&f.cpu, 5, NULL);
    HXREQUIRE_EQ_INT(1, (int)f.cpu.ecall_count);
    HXREQUIRE_EQ_INT(0, (int)f.cpu.trap_count);
}

HXTEST(ecall_does_not_retire_instruction) {
    /* The ecall didn't successfully complete (it exited the
     * dispatch loop with a trap), so it shouldn't be counted as
     * a retired instruction. */
    SysFixture f;
    fixture_init(&f);
    plant(&f, enc_ecall());

    vm_step(&f.cpu, 5, NULL);
    HXREQUIRE_EQ_INT(0, (int)f.cpu.instructions_retired);
}

HXTEST(ecall_resumable) {
    /* After an ecall, the scheduler (or test) can call vm_step
     * again and execution resumes at the instruction after the
     * ecall (PC was already advanced). */
    SysFixture f;
    fixture_init(&f);
    plant_at(&f, 0, enc_ecall());
    /* addi x1, x0, 42 at offset 4 */
    plant_at(&f, 4, 0x02A00093u);

    /* First call: hit ecall */
    vm_step(&f.cpu, 5, NULL);
    HXREQUIRE_EQ_INT(4, (int)f.cpu.pc);

    /* Resume: should run the ADDI */
    uint32_t used = 0;
    VmStepResult r = vm_step(&f.cpu, 5, &used);
    /* No more instructions plantd at PC=8, will trap */
    HXREQUIRE_EQ_INT(VM_STEP_TRAPPED, r);
    HXREQUIRE_EQ_INT(42, (int)f.cpu.regs[1]);
    HXREQUIRE_EQ_INT(1, (int)used);
}

/* ============================================================
 *  EBREAK
 * ============================================================ */

HXTEST(ebreak_returns_trapped) {
    SysFixture f;
    fixture_init(&f);
    plant(&f, enc_ebreak());

    uint32_t used = 0;
    VmStepResult r = vm_step(&f.cpu, 5, &used);
    HXREQUIRE_EQ_INT(VM_STEP_TRAPPED, r);
    HXREQUIRE_EQ_INT(TRAP_BREAKPOINT, f.cpu.trap_cause);
}

HXTEST(ebreak_does_not_advance_pc) {
    /* The debugger needs PC pointing at the ebreak so it can
     * replace the instruction and re-execute. */
    SysFixture f;
    fixture_init(&f);
    plant_at(&f, 8, enc_ebreak());
    f.cpu.pc = 8;

    vm_step(&f.cpu, 5, NULL);
    HXREQUIRE_EQ_INT(8, (int)f.cpu.pc);
    HXREQUIRE_EQ_INT(8, (int)f.cpu.trap_pc);
}

HXTEST(ebreak_bumps_trap_count) {
    SysFixture f;
    fixture_init(&f);
    plant(&f, enc_ebreak());

    vm_step(&f.cpu, 5, NULL);
    HXREQUIRE_EQ_INT(1, (int)f.cpu.trap_count);
    HXREQUIRE_EQ_INT(0, (int)f.cpu.ecall_count);
}

/* ============================================================
 *  CSR reads
 * ============================================================ */

HXTEST(csrrs_reads_mhartid) {
    /* mhartid = vm_id = 7 (set by fixture). Use CSRRS rd, csr, x0
     * which is the canonical "read CSR" idiom. */
    SysFixture f;
    fixture_init(&f);
    /* csrrs x1, mhartid (0xF14), x0 — funct3=0x2 */
    plant(&f, enc_csr(0xF14, 0, 0x2, 1));

    HXREQUIRE(run_one(&f));
    HXREQUIRE_EQ_INT(7, (int)f.cpu.regs[1]);
}

HXTEST(csrrs_reads_cycle_zero_initially) {
    SysFixture f;
    fixture_init(&f);
    /* csrrs x1, cycle (0xC00), x0 — read cycle (instructions retired) */
    plant(&f, enc_csr(0xC00, 0, 0x2, 1));

    HXREQUIRE(run_one(&f));
    /* This is the first retired instruction. The CSR is read
     * BEFORE the retirement counter ticks (see csr_read in
     * vm_core.c — it reads instructions_retired, which is bumped
     * by step_once only after execute_one returns true).
     *
     * So the value read here should be 0. */
    HXREQUIRE_EQ_INT(0, (int)f.cpu.regs[1]);
    /* After this instruction retires, the counter is 1. */
    HXREQUIRE_EQ_INT(1, (int)f.cpu.instructions_retired);
}

HXTEST(csrrs_reads_cycle_after_several_insns) {
    SysFixture f;
    fixture_init(&f);
    /* 3 NOPs, then csrrs x1, cycle, x0 */
    plant_at(&f, 0,  0x00000013u);   /* addi x0,x0,0 */
    plant_at(&f, 4,  0x00000013u);
    plant_at(&f, 8,  0x00000013u);
    plant_at(&f, 12, enc_csr(0xC00, 0, 0x2, 1));

    vm_step(&f.cpu, 4, NULL);
    /* After 3 retired NOPs, the cycle CSR reads 3 (the fourth
     * instruction's read happens before its own retirement). */
    HXREQUIRE_EQ_INT(3, (int)f.cpu.regs[1]);
}

HXTEST(csrrs_reads_cycleh) {
    /* Force a high-half value */
    SysFixture f;
    fixture_init(&f);
    f.cpu.instructions_retired = (uint64_t)0x12345678u << 32 | 0xABCDEF00u;
    plant(&f, enc_csr(0xC80, 0, 0x2, 1));

    HXREQUIRE(run_one(&f));
    HXREQUIRE_EQ_INT(0x12345678, (int)f.cpu.regs[1]);
}

HXTEST(csrrs_unknown_csr_returns_zero) {
    SysFixture f;
    fixture_init(&f);
    /* Unknown CSR address 0x000 */
    plant(&f, enc_csr(0x000, 0, 0x2, 1));

    HXREQUIRE(run_one(&f));
    HXREQUIRE_EQ_INT(0, (int)f.cpu.regs[1]);
}

/* ============================================================
 *  CSR writes — all no-ops in this shim, but the read-old-value
 *  side is observable
 * ============================================================ */

HXTEST(csrrw_reads_old_value) {
    /* CSRRW returns the OLD csr value in rd and replaces csr with rs1.
     * In our shim the replace is a no-op, but the read side works. */
    SysFixture f;
    fixture_init(&f);
    f.cpu.regs[2] = 0xDEADBEEFu;   /* value to "write" */
    /* csrrw x1, mhartid (=7), x2 */
    plant(&f, enc_csr(0xF14, 2, 0x1, 1));

    HXREQUIRE(run_one(&f));
    /* rd gets the OLD csr value */
    HXREQUIRE_EQ_INT(7, (int)f.cpu.regs[1]);
    /* CSR write was ignored; reading mhartid again still returns 7 */
    /* (We can't easily verify a second read in this single-instruction
     * test, but the shim's contract is that writes are no-ops.) */
}

HXTEST(csrrwi_uses_immediate) {
    SysFixture f;
    fixture_init(&f);
    /* csrrwi x1, mhartid, 0x15 — funct3=0x5, rs1 field IS the immediate */
    plant(&f, enc_csr(0xF14, 0x15, 0x5, 1));

    HXREQUIRE(run_one(&f));
    /* Reads old CSR value (mhartid = 7) */
    HXREQUIRE_EQ_INT(7, (int)f.cpu.regs[1]);
}

HXTEST(csrrs_zero_source_does_not_write) {
    /* CSRRS with rs1=x0 is the canonical "read-only access".
     * Our csr_write is a no-op anyway, but the logic shouldn't
     * even invoke it. We can't directly observe this, but we
     * can confirm the instruction completes normally. */
    SysFixture f;
    fixture_init(&f);
    plant(&f, enc_csr(0xC00, 0, 0x2, 1));   /* csrrs x1, cycle, x0 */

    HXREQUIRE(run_one(&f));
    /* Sanity check: read returned a value, PC advanced */
    HXREQUIRE_EQ_INT(0, (int)f.cpu.regs[1]);
    HXREQUIRE_EQ_INT(4, (int)f.cpu.pc);
}

HXTEST(csrrc_basic) {
    /* CSRRC: rd = csr; csr &= ~rs1. */
    SysFixture f;
    fixture_init(&f);
    f.cpu.regs[2] = 0xFFFFFFFFu;
    plant(&f, enc_csr(0xF14, 2, 0x3, 1));   /* csrrc x1, mhartid, x2 */

    HXREQUIRE(run_one(&f));
    /* Old value */
    HXREQUIRE_EQ_INT(7, (int)f.cpu.regs[1]);
}

HXTEST(csr_invalid_funct3_traps) {
    /* funct3 = 0x4 is unassigned in SYSTEM. */
    SysFixture f;
    fixture_init(&f);
    plant(&f, enc_csr(0xC00, 0, 0x4, 1));

    uint32_t used = 0;
    VmStepResult r = vm_step(&f.cpu, 1, &used);
    HXREQUIRE_EQ_INT(VM_STEP_TRAPPED, r);
    HXREQUIRE_EQ_INT(TRAP_ILLEGAL_INSTR, f.cpu.trap_cause);
}

HXTEST(csr_write_to_x0_squashed) {
    /* The dispatcher already squashes writes to x0, but let's
     * verify CSR reads composed with rd=x0 don't leave garbage. */
    SysFixture f;
    fixture_init(&f);
    plant(&f, enc_csr(0xF14, 0, 0x2, 0));   /* csrrs x0, mhartid, x0 */

    HXREQUIRE(run_one(&f));
    HXREQUIRE_EQ_INT(0, (int)f.cpu.regs[0]);
}

/* ============================================================
 *  Sequencing
 * ============================================================ */

HXTEST(ecall_in_middle_of_quantum) {
    /* A few ALU instructions then an ECALL. The dispatcher should
     * report VM_STEP_ECALL with used = count up to the ecall. */
    SysFixture f;
    fixture_init(&f);
    plant_at(&f, 0, 0x00100093u);   /* addi x1, x0, 1 */
    plant_at(&f, 4, 0x00200113u);   /* addi x2, x0, 2 */
    plant_at(&f, 8, enc_ecall());

    uint32_t used = 0;
    VmStepResult r = vm_step(&f.cpu, 10, &used);
    HXREQUIRE_EQ_INT(VM_STEP_ECALL, r);
    /* Two ADDIs retired, then ECALL exited. The ECALL itself
     * doesn't count as retired. */
    HXREQUIRE_EQ_INT(2, (int)used);
    HXREQUIRE_EQ_INT(1, (int)f.cpu.regs[1]);
    HXREQUIRE_EQ_INT(2, (int)f.cpu.regs[2]);
    /* PC advanced past the ecall */
    HXREQUIRE_EQ_INT(12, (int)f.cpu.pc);
}

/* ============================================================
 *  Test runner
 * ============================================================ */

HXTESTS_MAIN()
