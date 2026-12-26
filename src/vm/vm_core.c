/* ============================================================
 *  vm_core.c — VM core implementation
 *  See vm/vm_core.h for the public contract.
 *
 *  This file currently provides:
 *    - Lifecycle:    vm_init, vm_reset
 *    - Memory:       vm_translate_*, vm_read_u32, vm_write_u32,
 *                    vm_copy_*_guest
 *    - Dispatcher:   vm_step (fetch + decode skeleton; instruction
 *                    semantics added in subsequent chunks)
 *
 *  The dispatcher today only handles the fetch path and reports
 *  TRAP_ILLEGAL_INSTR for any real instruction. Each subsequent
 *  chunk fills in instruction classes (RV32I ALU, loads/stores,
 *  branches/jumps, M extension, C extension expansion).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

/* This file is the interpreter hot path — fetch/decode/execute runs
 * for every guest instruction. Size-optimized builds compile the
 * rest of the host at -Os; we pin THIS translation unit to -O2 so
 * the dispatch loop stays fast regardless of the command-line -O
 * level. (GCC/Clang extension; supported by every toolchain we use:
 * mingw, the riscv-none-elf cross, and desktop gcc/clang.) If a
 * future compiler lacks it, the pragma is ignored and the file just
 * inherits the command-line level — correct, just not speed-pinned. */
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC optimize ("O2")
#endif

#include "config.h"
#include "vm_fpu.h"
#include "vm_decode.h"
#include "vm_jit_t2.h"
#if VM_JIT && !defined(__thumb2__)
#  error "VM_JIT: the translator writes Thumb-2, for a Cortex-M3, M4 or M7"
#endif
#if VM_JIT
_Static_assert(sizeof(VmJitRegion) == 16, "VmJitRegion: the translated code indexes it by 16");
_Static_assert(offsetof(VmJitCtx, r) == 0, "VmJitCtx: its regions first");
_Static_assert(sizeof(VmJitTarget) == 8, "VmJitTarget: the translated code indexes it by 8");
#endif
#include "vm/vm_core.h"
#include <stddef.h>
#include <string.h>

/* ============================================================
 *  Lifecycle
 * ============================================================ */

void vm_init(VmCpu *cpu, uint16_t vm_id) {
    if (!cpu) return;
    vm_code_changed();
    memset(cpu, 0, sizeof(*cpu));
    cpu->vm_id = vm_id;
    /* 0 is a valid vm_id, so the "not waiting on a child" sentinel
     * must be explicit — memset's zero would mean "waiting on vm 0". */
    cpu->block_child_vm = UINT16_MAX;
}

void vm_reset(VmCpu *cpu) {
    if (!cpu) return;
    vm_code_changed();

    VmRegion saved_regions[VM_REGION_COUNT];
    VmRegion saved_l2 = cpu->l2_shared;
    memcpy(saved_regions, cpu->regions, sizeof(saved_regions));
    uint16_t saved_id = cpu->vm_id;

    memset(cpu, 0, sizeof(*cpu));

    memcpy(cpu->regions, saved_regions, sizeof(saved_regions));
    cpu->l2_shared = saved_l2;
    cpu->vm_id = saved_id;
    cpu->block_child_vm = UINT16_MAX;
}

/* ============================================================
 *  Memory access — internal fast paths
 *
 *  The dispatcher calls these inline on every load/store/fetch.
 *  They do the top-2-bits region split, bounds-check, and
 *  return a host pointer (or NULL on fault). On fault they set
 *  trap state on the CPU; the caller (the dispatcher) is
 *  expected to check trap_cause and bail.
 * ============================================================ */

/* Pick the (region, offset) pair for an address. Most regions are a
 * straight 2-bit selector / 30-bit offset split. SHARED is split a
 * second time at bit 29 so we can carry an L2 sub-region (PSRAM on
 * the MCU) alongside the existing system-wide mailbox storage:
 *
 *     0xC000_0000 - 0xDFFF_FFFF  -> regions[SHARED]  (L1; bit 29 = 0)
 *     0xE000_0000 - 0xFFFF_FFFF  -> l2_shared        (L2; bit 29 = 1)
 *
 * When l2_shared.length is 0 (the default; embedder didn't install
 * an L2 backing), an access to the upper half just fails the bounds
 * check and traps — matching the pre-split behavior bit-for-bit. */
/* Every load and store runs these: inline, even where the compiler
 * would rather call them (the interpreter's loop is big). */
#if defined(__GNUC__)
#  define XLAT_INLINE static inline __attribute__((always_inline))
#else
#  define XLAT_INLINE static inline
#endif

XLAT_INLINE VmRegion *xlat_pick(VmCpu *cpu, uint32_t addr, uint32_t *out_off) {
    uint32_t region = addr >> 30;
    if (region == VM_REGION_SHARED) {
        if (addr & 0x20000000u) {
            *out_off = addr & 0x1FFFFFFFu;
            return &cpu->l2_shared;
        }
        *out_off = addr & 0x1FFFFFFFu;
        return &cpu->regions[VM_REGION_SHARED];
    }
    *out_off = addr & 0x3FFFFFFFu;
    return &cpu->regions[region];
}

XLAT_INLINE const uint8_t *xlat_read(VmCpu *cpu,
                                       uint32_t addr,
                                       uint32_t size,
                                       VmTrapCause fault_cause) {
    uint32_t offset;
    VmRegion *r = xlat_pick(cpu, addr, &offset);

    /* Region must be populated and the access must fit. */
    if (r->length == 0 || offset > r->length || size > r->length - offset) {
        cpu->trap_cause = fault_cause;
        cpu->trap_pc    = cpu->pc;
        cpu->trap_addr  = addr;
        return NULL;
    }
    return r->base + offset;
}

XLAT_INLINE uint8_t *xlat_write(VmCpu *cpu,
                                  uint32_t addr,
                                  uint32_t size) {
    uint32_t offset;
    VmRegion *r = xlat_pick(cpu, addr, &offset);

    if (r->length == 0 || offset > r->length || size > r->length - offset) {
        cpu->trap_cause = TRAP_STORE_FAULT;
        cpu->trap_pc    = cpu->pc;
        cpu->trap_addr  = addr;
        return NULL;
    }
    if (!r->writable) {
        cpu->trap_cause = TRAP_STORE_RO;
        cpu->trap_pc    = cpu->pc;
        cpu->trap_addr  = addr;
        return NULL;
    }
    return r->base + offset;
}

/* ============================================================
 *  Memory access — public API
 *
 *  Used by ECALL handlers, debuggers, and tests. The dispatcher
 *  uses the inline static versions above for the hot path.
 * ============================================================ */

const void *vm_translate_read(VmCpu *cpu, uint32_t addr, uint32_t size) {
    if (!cpu || size == 0) return NULL;
    return xlat_read(cpu, addr, size, TRAP_LOAD_FAULT);
}

void *vm_translate_write(VmCpu *cpu, uint32_t addr, uint32_t size) {
    if (!cpu || size == 0) return NULL;
    return xlat_write(cpu, addr, size);
}

uint32_t vm_read_u32(VmCpu *cpu, uint32_t addr) {
    if (!cpu) return 0;
    if (addr & 0x3u) {
        cpu->trap_cause = TRAP_LOAD_MISALIGNED;
        cpu->trap_pc    = cpu->pc;
        cpu->trap_addr  = addr;
        return 0;
    }
    const uint8_t *p = xlat_read(cpu, addr, 4, TRAP_LOAD_FAULT);
    if (!p) return 0;

    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

bool vm_write_u32(VmCpu *cpu, uint32_t addr, uint32_t value) {
    if (!cpu) return false;
    if (addr & 0x3u) {
        cpu->trap_cause = TRAP_STORE_MISALIGNED;
        cpu->trap_pc    = cpu->pc;
        cpu->trap_addr  = addr;
        return false;
    }
    uint8_t *p = xlat_write(cpu, addr, 4);
    if (!p) return false;
    memcpy(p, &value, 4);
    return true;
}

bool vm_copy_from_guest(VmCpu *cpu, void *dst, uint32_t guest_src, uint32_t n) {
    if (!cpu || !dst || n == 0) return false;
    const uint8_t *p = xlat_read(cpu, guest_src, n, TRAP_LOAD_FAULT);
    if (!p) return false;
    memcpy(dst, p, n);
    return true;
}

bool vm_copy_to_guest(VmCpu *cpu, uint32_t guest_dst, const void *src, uint32_t n) {
    if (!cpu || !src || n == 0) return false;
    uint8_t *p = xlat_write(cpu, guest_dst, n);
    if (!p) return false;
    memcpy(p, src, n);
    return true;
}

/* ============================================================
 *  Instruction fetch
 *
 *  RV32IMC instructions are either 32-bit (low 2 bits == 0b11)
 *  or 16-bit compressed (any other low 2 bits).
 *
 *  Reads the next halfword at PC; if it's a 32-bit instruction
 *  reads the next halfword too. Returns full instruction bits
 *  in *out_insn and size (2 or 4) in *out_size.
 * ============================================================ */

static inline bool fetch_instruction(VmCpu *cpu,
                                     uint32_t *out_insn,
                                     uint32_t *out_size) {
    if (cpu->pc & 0x1u) {
        cpu->trap_cause = TRAP_INSTR_MISALIGNED;
        cpu->trap_pc    = cpu->pc;
        cpu->trap_addr  = cpu->pc;
        return false;
    }

    const uint8_t *p = xlat_read(cpu, cpu->pc, 2, TRAP_INSTR_FETCH_FAULT);
    if (!p) return false;

    uint16_t lo;
    memcpy(&lo, p, 2);

    if ((lo & 0x3u) == 0x3u) {
        p = xlat_read(cpu, cpu->pc + 2, 2, TRAP_INSTR_FETCH_FAULT);
        if (!p) return false;
        uint16_t hi;
        memcpy(&hi, p, 2);
        *out_insn = ((uint32_t)hi << 16) | (uint32_t)lo;
        *out_size = 4;
    } else {
        *out_insn = (uint32_t)lo;
        *out_size = 2;
    }
    return true;
}

/* ============================================================
 *  Instruction decode helpers
 *
 *  RV32 encodings are dense and share a few common bit ranges
 *  across formats. These accessors extract them cleanly:
 *
 *    opcode = insn[6:0]
 *    rd     = insn[11:7]
 *    funct3 = insn[14:12]
 *    rs1    = insn[19:15]
 *    rs2    = insn[24:20]
 *    funct7 = insn[31:25]
 *
 *  Immediate-format extractors sign-extend the assembled value
 *  to int32_t using shift-then-arithmetic-shift, which is the
 *  portable way that avoids implementation-defined behavior on
 *  signed shifts.
 * ============================================================ */

static inline uint32_t opcode_of(uint32_t insn) { return insn & 0x7Fu; }
static inline uint32_t rd_of(uint32_t insn)     { return (insn >> 7) & 0x1Fu; }
static inline uint32_t funct3_of(uint32_t insn) { return (insn >> 12) & 0x7u; }
static inline uint32_t rs1_of(uint32_t insn)    { return (insn >> 15) & 0x1Fu; }
static inline uint32_t rs2_of(uint32_t insn)    { return (insn >> 20) & 0x1Fu; }
static inline uint32_t funct7_of(uint32_t insn) { return (insn >> 25) & 0x7Fu; }

/* I-type 12-bit immediate, sign-extended to int32_t.
 *   bits[31:20] of instruction → signed 12-bit value */
static inline int32_t imm_i(uint32_t insn) {
    /* Move the 12-bit field into the high bits of a uint32, then
     * arithmetic-shift right as a signed int32. This sign-extends
     * portably regardless of how the C implementation handles
     * shifts of negative values. */
    return ((int32_t)insn) >> 20;
}

/* S-type 12-bit immediate (used by stores). Split across two
 * fields: imm[11:5] at bits[31:25], imm[4:0] at bits[11:7]. */
static inline int32_t imm_s(uint32_t insn) {
    uint32_t hi = (insn >> 25) & 0x7Fu;
    uint32_t lo = (insn >> 7)  & 0x1Fu;
    uint32_t combined = (hi << 5) | lo;
    /* Sign-extend the 12-bit value: shift left to put bit 11 at
     * bit 31, then arithmetic shift right. */
    return ((int32_t)(combined << 20)) >> 20;
}

/* B-type 13-bit immediate (used by branches). The low bit is
 * implicitly zero (branches are 2-byte aligned), so the encoded
 * field holds bits [12:1].
 *
 *   imm[12]   = insn[31]
 *   imm[10:5] = insn[30:25]
 *   imm[4:1]  = insn[11:8]
 *   imm[11]   = insn[7]
 *   imm[0]    = 0 */
static inline int32_t imm_b(uint32_t insn) {
    uint32_t b12 = (insn >> 31) & 0x1u;
    uint32_t b11 = (insn >> 7)  & 0x1u;
    uint32_t b10_5 = (insn >> 25) & 0x3Fu;
    uint32_t b4_1  = (insn >> 8)  & 0xFu;
    uint32_t combined = (b12 << 12) | (b11 << 11) |
                        (b10_5 << 5) | (b4_1 << 1);
    /* Sign-extend a 13-bit value: shift to put bit 12 at bit 31,
     * then arithmetic shift back. */
    return ((int32_t)(combined << 19)) >> 19;
}

/* J-type 21-bit immediate (used by JAL). Low bit is implicitly
 * zero; encoded field holds bits [20:1].
 *
 *   imm[20]    = insn[31]
 *   imm[10:1]  = insn[30:21]
 *   imm[11]    = insn[20]
 *   imm[19:12] = insn[19:12]
 *   imm[0]     = 0 */
static inline int32_t imm_j(uint32_t insn) {
    uint32_t b20    = (insn >> 31) & 0x1u;
    uint32_t b19_12 = (insn >> 12) & 0xFFu;
    uint32_t b11    = (insn >> 20) & 0x1u;
    uint32_t b10_1  = (insn >> 21) & 0x3FFu;
    uint32_t combined = (b20 << 20) | (b19_12 << 12) |
                        (b11 << 11) | (b10_1 << 1);
    /* Sign-extend a 21-bit value. */
    return ((int32_t)(combined << 11)) >> 11;
}

/* U-type 20-bit upper immediate, sign-extended and placed at
 * bits [31:12] of the result (low 12 bits zero). LUI and AUIPC. */
static inline int32_t imm_u(uint32_t insn) {
    return (int32_t)(insn & 0xFFFFF000u);
}

/* Shift amount from I-type encoding: bits [24:20]. */
static inline uint32_t shamt_of(uint32_t insn) {
    return (insn >> 20) & 0x1Fu;
}

/* ============================================================
 *  Portable arithmetic-shift-right of a 32-bit value
 *
 *  C's right-shift on signed types is implementation-defined for
 *  negative values. Every compiler we care about does arithmetic
 *  shift, but we don't depend on that — we compute the sign-
 *  extended result explicitly.
 * ============================================================ */

static inline uint32_t sra32(uint32_t v, uint32_t shift) {
    uint32_t s = shift & 0x1Fu;
    if (s == 0) return v;
    uint32_t result = v >> s;
    if (v & 0x80000000u) {
        /* Set the high `s` bits to 1. */
        result |= (uint32_t)~((1u << (32 - s)) - 1u);
    }
    return result;
}

/* ============================================================
 *  CSR access
 *
 *  Only a handful of CSRs are implemented (see vm_core.h). All
 *  others read as 0 and ignore writes — a deliberate shim so
 *  stock crt0 code that touches CSRs unconditionally doesn't
 *  trap.
 *
 *  csr_read returns the current value (0 for unknown CSRs).
 *  csr_write applies the new value where supported (no-op for
 *  unknown CSRs). Neither traps.
 * ============================================================ */

#define CSR_FFLAGS    0x001u
#define CSR_FRM       0x002u
#define CSR_FCSR      0x003u
#define CSR_CYCLE     0xC00u
#define CSR_HPMCOUNTER3   0xC03u    /* floating-point operations retired */
#define CSR_HPMCOUNTER3H  0xC83u
#define CSR_INSTRET   0xC02u
#define CSR_CYCLEH    0xC80u
#define CSR_INSTRETH  0xC82u
#define CSR_MHARTID   0xF14u

static inline uint32_t csr_read(VmCpu *cpu, uint32_t csr) {
    switch (csr) {
    case CSR_FFLAGS:
    case CSR_FRM:
    case CSR_FCSR:
        cpu->fcsr |= vm_fpu_host_take();   /* the host FPU's flags since the last look */
        return csr == CSR_FCSR ? cpu->fcsr & 0xFFu
             : csr == CSR_FRM  ? VM_FRM(cpu) : cpu->fcsr & 0x1Fu;
    case CSR_CYCLE:
    case CSR_INSTRET:
        return (uint32_t)(cpu->instructions_retired & 0xFFFFFFFFu);
    case CSR_CYCLEH:
    case CSR_INSTRETH:
        return (uint32_t)(cpu->instructions_retired >> 32);
    case CSR_HPMCOUNTER3:
        return (uint32_t)(cpu->flops_retired & 0xFFFFFFFFu);
    case CSR_HPMCOUNTER3H:
        return (uint32_t)(cpu->flops_retired >> 32);
    case CSR_MHARTID:
        return (uint32_t)cpu->vm_id;
    default:
        return 0;
    }
}

static inline void csr_write(VmCpu *cpu, uint32_t csr, uint32_t value) {
    /* The floating-point CSRs are the writable ones (csr_read, which
     * every CSR instruction calls first, has already taken the host's
     * flags into fcsr); the counters ignore writes. */
    switch (csr) {
    case CSR_FFLAGS: cpu->fcsr = (cpu->fcsr & ~0x1Fu) | (value & 0x1Fu);        break;
    case CSR_FRM:    cpu->fcsr = (cpu->fcsr & 0x1Fu) | ((value & 0x7u) << 5);   break;
    case CSR_FCSR:   cpu->fcsr = value & 0xFFu;                                 break;
    default: break;
    }
}

/* ============================================================
 *  C extension expander
 *
 *  Each 16-bit compressed instruction maps to exactly one 32-bit
 *  instruction with identical semantics. We decode the compressed
 *  encoding's quadrant + funct fields, extract the immediate using
 *  the format's specific bit shuffle, and assemble the 32-bit
 *  equivalent. The dispatcher then runs the 32-bit form through
 *  the normal switch.
 *
 *  Returns the 32-bit instruction on success, or 0 (an illegal
 *  encoding under the existing decoder) when the compressed form
 *  is reserved/illegal. The caller (execute_one) detects this by
 *  checking for the all-zeros result.
 *
 *  The compressed register fields rs1', rs2', rd' are 3-bit
 *  indices into x8..x15. We map them by ORing 8 onto the value.
 *
 *  The immediate-bit shuffles are different for every encoding and
 *  hand-coded per the RISC-V C spec tables. Each is commented in
 *  place.
 * ============================================================ */

/* Build a 32-bit R-type instruction. */
static inline uint32_t mk_r(uint32_t f7, uint32_t rs2,
                            uint32_t rs1, uint32_t f3,
                            uint32_t rd, uint32_t op) {
    return (f7 << 25) | (rs2 << 20) | (rs1 << 15) |
           (f3 << 12) | (rd << 7) | op;
}

/* Build a 32-bit I-type instruction. imm12 is the low 12 bits of
 * the immediate (signed); we don't sign-extend here, the
 * dispatcher's imm_i does that. */
static inline uint32_t mk_i(uint32_t imm12, uint32_t rs1,
                            uint32_t f3, uint32_t rd, uint32_t op) {
    return ((imm12 & 0xFFFu) << 20) | (rs1 << 15) |
           (f3 << 12) | (rd << 7) | op;
}

/* Build a 32-bit S-type instruction. imm12 is the low 12 bits. */
static inline uint32_t mk_s(uint32_t imm12, uint32_t rs2, uint32_t rs1,
                            uint32_t f3, uint32_t op) {
    uint32_t hi = (imm12 >> 5) & 0x7Fu;
    uint32_t lo = imm12 & 0x1Fu;
    return (hi << 25) | (rs2 << 20) | (rs1 << 15) |
           (f3 << 12) | (lo << 7) | op;
}

/* Build a 32-bit B-type instruction. imm is the signed byte
 * offset (must be even). */
static inline uint32_t mk_b(uint32_t imm, uint32_t rs2, uint32_t rs1,
                            uint32_t f3, uint32_t op) {
    uint32_t b12 = (imm >> 12) & 0x1u;
    uint32_t b11 = (imm >> 11) & 0x1u;
    uint32_t b10_5 = (imm >> 5) & 0x3Fu;
    uint32_t b4_1 = (imm >> 1) & 0xFu;
    return (b12 << 31) | (b10_5 << 25) | (rs2 << 20) | (rs1 << 15) |
           (f3 << 12) | (b4_1 << 8) | (b11 << 7) | op;
}

/* Build a 32-bit U-type instruction. imm is placed in upper 20 bits. */
static inline uint32_t mk_u(uint32_t imm, uint32_t rd, uint32_t op) {
    return (imm & 0xFFFFF000u) | (rd << 7) | op;
}

/* Build a 32-bit J-type instruction. imm is the signed byte offset. */
static inline uint32_t mk_j(uint32_t imm, uint32_t rd, uint32_t op) {
    uint32_t b20 = (imm >> 20) & 0x1u;
    uint32_t b19_12 = (imm >> 12) & 0xFFu;
    uint32_t b11 = (imm >> 11) & 0x1u;
    uint32_t b10_1 = (imm >> 1) & 0x3FFu;
    return (b20 << 31) | (b10_1 << 21) | (b11 << 20) | (b19_12 << 12) |
           (rd << 7) | op;
}

/* Sign-extend an N-bit value held in low bits of a uint32_t to int32_t. */
static inline int32_t sign_extend(uint32_t v, int bits) {
    uint32_t shift = (uint32_t)(32 - bits);
    return ((int32_t)(v << shift)) >> shift;
}

/* Compressed-register decoder: 3-bit field → x8..x15. */
static inline uint32_t creg(uint32_t f3) { return f3 + 8; }

/* The expander. c is the 16-bit compressed instruction; returns
 * the equivalent 32-bit instruction or 0 on illegal/reserved. */
static uint32_t expand_compressed(uint16_t c) {
    uint32_t quadrant = c & 0x3u;
    uint32_t f3       = (c >> 13) & 0x7u;

    if (quadrant == 0) {
        /* === QUADRANT 0 === */
        switch (f3) {
        case 0x0: {
            /* C.ADDI4SPN: addi rd', x2, nzuimm[9:2]
             *   c[12:11] = nzuimm[5:4]
             *   c[10:7]  = nzuimm[9:6]
             *   c[6]     = nzuimm[2]
             *   c[5]     = nzuimm[3]
             * Zero immediate is reserved (illegal). */
            uint32_t rd_p = creg((c >> 2) & 0x7u);
            uint32_t imm =
                (((c >> 11) & 0x3u) << 4) |
                (((c >> 7)  & 0xFu) << 6) |
                (((c >> 6)  & 0x1u) << 2) |
                (((c >> 5)  & 0x1u) << 3);
            if (imm == 0) return 0;
            return mk_i(imm, /*x2*/2, 0x0, rd_p, 0x13);
        }
        case 0x2: {
            /* C.LW: lw rd', uimm(rs1')
             *   c[12:10] = uimm[5:3]
             *   c[6]     = uimm[2]
             *   c[5]     = uimm[6] */
            uint32_t rd_p  = creg((c >> 2) & 0x7u);
            uint32_t rs1_p = creg((c >> 7) & 0x7u);
            uint32_t imm =
                (((c >> 10) & 0x7u) << 3) |
                (((c >> 6)  & 0x1u) << 2) |
                (((c >> 5)  & 0x1u) << 6);
            return mk_i(imm, rs1_p, 0x2, rd_p, 0x03);
        }
        case 0x6: {
            /* C.SW: sw rs2', uimm(rs1') — same imm layout as C.LW */
            uint32_t rs2_p = creg((c >> 2) & 0x7u);
            uint32_t rs1_p = creg((c >> 7) & 0x7u);
            uint32_t imm =
                (((c >> 10) & 0x7u) << 3) |
                (((c >> 6)  & 0x1u) << 2) |
                (((c >> 5)  & 0x1u) << 6);
            return mk_s(imm, rs2_p, rs1_p, 0x2, 0x23);
        }
        case 0x1:     /* C.FLD: fld rd', uimm(rs1'), uimm[5:3]=c[12:10], uimm[7:6]=c[6:5] */
        case 0x5: {   /* C.FSD: fsd rs2', uimm(rs1'), the same */
            uint32_t r_p   = creg((c >> 2) & 0x7u);
            uint32_t rs1_p = creg((c >> 7) & 0x7u);
            uint32_t imm = (((c >> 10) & 0x7u) << 3) | (((c >> 5) & 0x3u) << 6);
            return f3 == 0x1 ? mk_i(imm, rs1_p, 0x3, r_p, 0x07) : mk_s(imm, r_p, rs1_p, 0x3, 0x27);
        }
        case 0x3:     /* C.FLW (RV32): flw rd', uimm(rs1'), C.LW's layout */
        case 0x7: {   /* C.FSW (RV32): fsw rs2', uimm(rs1') */
            uint32_t r_p   = creg((c >> 2) & 0x7u);
            uint32_t rs1_p = creg((c >> 7) & 0x7u);
            uint32_t imm =
                (((c >> 10) & 0x7u) << 3) |
                (((c >> 6)  & 0x1u) << 2) |
                (((c >> 5)  & 0x1u) << 6);
            return f3 == 0x3 ? mk_i(imm, rs1_p, 0x2, r_p, 0x07) : mk_s(imm, r_p, rs1_p, 0x2, 0x27);
        }
        default:
            return 0;   /* reserved */
        }
    }

    if (quadrant == 1) {
        /* === QUADRANT 1 === */
        switch (f3) {
        case 0x0: {
            /* C.NOP (rd=0, nzimm=0) or C.ADDI rd, nzimm
             *   c[12]   = imm[5] (sign bit)
             *   c[6:2]  = imm[4:0]
             * rd != 0; nzimm = 0 with rd != 0 is a HINT (legal nop). */
            uint32_t rd = (c >> 7) & 0x1Fu;
            uint32_t imm = (((c >> 12) & 0x1u) << 5) | ((c >> 2) & 0x1Fu);
            int32_t simm = sign_extend(imm, 6);
            /* If rd=0 and imm=0, this is C.NOP — expand to addi x0,x0,0
             * which the dispatcher treats as a no-op (writes to x0
             * get squashed). */
            return mk_i((uint32_t)simm, rd, 0x0, rd, 0x13);
        }
        case 0x1: {
            /* C.JAL: jal x1, offset
             *   Imm layout (offset is signed, byte-addressed, bit 0 = 0):
             *     c[12]   = imm[11]  (sign)
             *     c[11]   = imm[4]
             *     c[10:9] = imm[9:8]
             *     c[8]    = imm[10]
             *     c[7]    = imm[6]
             *     c[6]    = imm[7]
             *     c[5:3]  = imm[3:1]
             *     c[2]    = imm[5] */
            uint32_t imm =
                (((c >> 12) & 0x1u) << 11) |
                (((c >> 11) & 0x1u) << 4)  |
                (((c >> 9)  & 0x3u) << 8)  |
                (((c >> 8)  & 0x1u) << 10) |
                (((c >> 7)  & 0x1u) << 6)  |
                (((c >> 6)  & 0x1u) << 7)  |
                (((c >> 3)  & 0x7u) << 1)  |
                (((c >> 2)  & 0x1u) << 5);
            int32_t simm = sign_extend(imm, 12);
            return mk_j((uint32_t)simm, /*x1*/1, 0x6F);
        }
        case 0x2: {
            /* C.LI: addi rd, x0, imm
             *   c[12]   = imm[5] (sign)
             *   c[6:2]  = imm[4:0]
             * rd != 0; rd=0 is a HINT (we still expand it). */
            uint32_t rd = (c >> 7) & 0x1Fu;
            uint32_t imm = (((c >> 12) & 0x1u) << 5) | ((c >> 2) & 0x1Fu);
            int32_t simm = sign_extend(imm, 6);
            return mk_i((uint32_t)simm, /*x0*/0, 0x0, rd, 0x13);
        }
        case 0x3: {
            /* C.ADDI16SP (rd=2) or C.LUI (rd!=2, rd!=0)
             * rd=0 with these encodings is reserved.
             *
             * C.ADDI16SP: addi x2, x2, nzimm
             *   c[12]   = nzimm[9]  (sign)
             *   c[6]    = nzimm[4]
             *   c[5]    = nzimm[6]
             *   c[4:3]  = nzimm[8:7]
             *   c[2]    = nzimm[5]
             *
             * C.LUI: lui rd, nzimm
             *   c[12]   = nzimm[17] (sign)
             *   c[6:2]  = nzimm[16:12]
             *   (low 12 bits of result are zero) */
            uint32_t rd = (c >> 7) & 0x1Fu;
            if (rd == 0) return 0;
            if (rd == 2) {
                uint32_t imm =
                    (((c >> 12) & 0x1u) << 9) |
                    (((c >> 6)  & 0x1u) << 4) |
                    (((c >> 5)  & 0x1u) << 6) |
                    (((c >> 3)  & 0x3u) << 7) |
                    (((c >> 2)  & 0x1u) << 5);
                if (imm == 0) return 0;
                int32_t simm = sign_extend(imm, 10);
                return mk_i((uint32_t)simm, /*x2*/2, 0x0, /*x2*/2, 0x13);
            }
            /* C.LUI */
            uint32_t imm =
                (((c >> 12) & 0x1u) << 17) |
                (((c >> 2)  & 0x1Fu) << 12);
            if (imm == 0) return 0;
            int32_t simm = sign_extend(imm, 18);
            return mk_u((uint32_t)simm, rd, 0x37);
        }
        case 0x4: {
            /* Sub-quadrant on c[11:10]:
             *   00: C.SRLI rd', shamt
             *   01: C.SRAI rd', shamt
             *   10: C.ANDI rd', imm
             *   11: ALU on c[6:5]:
             *        00 C.SUB / 01 C.XOR / 10 C.OR / 11 C.AND */
            uint32_t sub   = (c >> 10) & 0x3u;
            uint32_t rd_p  = creg((c >> 7) & 0x7u);
            if (sub == 0x0 || sub == 0x1) {
                /* Shifts: c[12]=shamt[5] (must be 0 in RV32C),
                 *         c[6:2]=shamt[4:0]
                 * shamt[5] != 0 is reserved in RV32. */
                uint32_t shamt5 = (c >> 12) & 0x1u;
                uint32_t shamt40 = (c >> 2) & 0x1Fu;
                if (shamt5 != 0) return 0;
                /* SRLI: funct7=0x00, funct3=0x5
                 * SRAI: funct7=0x20, funct3=0x5 */
                uint32_t f7 = (sub == 0x1) ? 0x20u : 0x00u;
                return mk_i((f7 << 5) | shamt40,
                            rd_p, 0x5, rd_p, 0x13);
            }
            if (sub == 0x2) {
                /* C.ANDI rd', imm
                 *   c[12]=imm[5] (sign), c[6:2]=imm[4:0] */
                uint32_t imm = (((c >> 12) & 0x1u) << 5) |
                               ((c >> 2) & 0x1Fu);
                int32_t simm = sign_extend(imm, 6);
                return mk_i((uint32_t)simm, rd_p, 0x7, rd_p, 0x13);
            }
            /* sub == 0x3: ALU ops */
            uint32_t rs2_p = creg((c >> 2) & 0x7u);
            uint32_t op    = (c >> 5) & 0x3u;
            /* The c[12] bit selects between RV32C base ops (=0)
             * and would select RV64/wider variants (=1). For RV32
             * c[12]=1 with sub==3 is reserved. */
            if (((c >> 12) & 0x1u) != 0) return 0;
            switch (op) {
            case 0x0: /* C.SUB → sub */
                return mk_r(0x20, rs2_p, rd_p, 0x0, rd_p, 0x33);
            case 0x1: /* C.XOR → xor */
                return mk_r(0x00, rs2_p, rd_p, 0x4, rd_p, 0x33);
            case 0x2: /* C.OR → or */
                return mk_r(0x00, rs2_p, rd_p, 0x6, rd_p, 0x33);
            case 0x3: /* C.AND → and */
                return mk_r(0x00, rs2_p, rd_p, 0x7, rd_p, 0x33);
            }
            return 0;   /* unreachable */
        }
        case 0x5: {
            /* C.J: jal x0, offset — same imm format as C.JAL */
            uint32_t imm =
                (((c >> 12) & 0x1u) << 11) |
                (((c >> 11) & 0x1u) << 4)  |
                (((c >> 9)  & 0x3u) << 8)  |
                (((c >> 8)  & 0x1u) << 10) |
                (((c >> 7)  & 0x1u) << 6)  |
                (((c >> 6)  & 0x1u) << 7)  |
                (((c >> 3)  & 0x7u) << 1)  |
                (((c >> 2)  & 0x1u) << 5);
            int32_t simm = sign_extend(imm, 12);
            return mk_j((uint32_t)simm, /*x0*/0, 0x6F);
        }
        case 0x6:
        case 0x7: {
            /* C.BEQZ / C.BNEZ: branch if rs1' == 0 (or != 0)
             *   c[12]   = imm[8] (sign)
             *   c[11:10]= imm[4:3]
             *   c[6:5]  = imm[7:6]
             *   c[4:3]  = imm[2:1]
             *   c[2]    = imm[5] */
            uint32_t rs1_p = creg((c >> 7) & 0x7u);
            uint32_t imm =
                (((c >> 12) & 0x1u) << 8) |
                (((c >> 10) & 0x3u) << 3) |
                (((c >> 5)  & 0x3u) << 6) |
                (((c >> 3)  & 0x3u) << 1) |
                (((c >> 2)  & 0x1u) << 5);
            int32_t simm = sign_extend(imm, 9);
            uint32_t branch_f3 = (f3 == 0x6) ? 0x0 : 0x1;   /* beq vs bne */
            return mk_b((uint32_t)simm, /*x0*/0, rs1_p, branch_f3, 0x63);
        }
        }
        return 0;
    }

    /* quadrant == 2 */
    {
        /* === QUADRANT 2 === */
        switch (f3) {
        case 0x0: {
            /* C.SLLI: slli rd, rd, shamt
             *   c[12]=shamt[5] (must be 0 in RV32), c[6:2]=shamt[4:0]
             * rd != 0 (rd=0 is a HINT). */
            uint32_t rd = (c >> 7) & 0x1Fu;
            uint32_t shamt5 = (c >> 12) & 0x1u;
            uint32_t shamt40 = (c >> 2) & 0x1Fu;
            if (shamt5 != 0) return 0;
            /* SLLI: funct7=0x00, funct3=0x1 */
            return mk_i(shamt40, rd, 0x1, rd, 0x13);
        }
        case 0x2: {
            /* C.LWSP: lw rd, uimm(x2)
             *   c[12]   = uimm[5]
             *   c[6:4]  = uimm[4:2]
             *   c[3:2]  = uimm[7:6]
             * rd != 0 (rd=0 is reserved). */
            uint32_t rd = (c >> 7) & 0x1Fu;
            if (rd == 0) return 0;
            uint32_t imm =
                (((c >> 12) & 0x1u) << 5) |
                (((c >> 4)  & 0x7u) << 2) |
                (((c >> 2)  & 0x3u) << 6);
            return mk_i(imm, /*x2*/2, 0x2, rd, 0x03);
        }
        case 0x4: {
            /* Four sub-cases based on c[12] and whether rs2 (c[6:2]) is 0.
             *   c[12]=0, rs2=0:  C.JR rs1            → jalr x0, 0(rs1)
             *   c[12]=0, rs2!=0: C.MV rd, rs2        → add rd, x0, rs2
             *   c[12]=1, rs1=rs2=0: C.EBREAK         → ebreak
             *   c[12]=1, rs1!=0, rs2=0: C.JALR rs1   → jalr x1, 0(rs1)
             *   c[12]=1, rs1!=0, rs2!=0: C.ADD       → add rd, rd, rs2 */
            uint32_t rd_or_rs1 = (c >> 7) & 0x1Fu;
            uint32_t rs2       = (c >> 2) & 0x1Fu;
            uint32_t bit12     = (c >> 12) & 0x1u;

            if (bit12 == 0) {
                if (rs2 == 0) {
                    /* C.JR: rs1 != 0; rs1=0 is reserved */
                    if (rd_or_rs1 == 0) return 0;
                    return mk_i(0, rd_or_rs1, 0x0, /*x0*/0, 0x67);
                }
                /* C.MV: add rd, x0, rs2 */
                return mk_r(0x00, rs2, /*x0*/0, 0x0, rd_or_rs1, 0x33);
            }
            /* bit12 == 1 */
            if (rd_or_rs1 == 0 && rs2 == 0) {
                /* C.EBREAK */
                return 0x00100073u;
            }
            if (rs2 == 0) {
                /* C.JALR: jalr x1, 0(rs1) */
                return mk_i(0, rd_or_rs1, 0x0, /*x1*/1, 0x67);
            }
            /* C.ADD: add rd, rd, rs2; rd != 0 (rd=0 is reserved here) */
            if (rd_or_rs1 == 0) return 0;
            return mk_r(0x00, rs2, rd_or_rs1, 0x0, rd_or_rs1, 0x33);
        }
        case 0x6: {
            /* C.SWSP: sw rs2, uimm(x2)
             *   c[12:9] = uimm[5:2]
             *   c[8:7]  = uimm[7:6] */
            uint32_t rs2 = (c >> 2) & 0x1Fu;
            uint32_t imm =
                (((c >> 9) & 0xFu) << 2) |
                (((c >> 7) & 0x3u) << 6);
            return mk_s(imm, rs2, /*x2*/2, 0x2, 0x23);
        }
        case 0x1: {
            /* C.FLDSP: fld rd, uimm(x2), uimm[5]=c[12], uimm[4:3]=c[6:5],
             * uimm[8:6]=c[4:2]. f0 is a fine rd. */
            uint32_t rd = (c >> 7) & 0x1Fu;
            uint32_t imm =
                (((c >> 12) & 0x1u) << 5) |
                (((c >> 5)  & 0x3u) << 3) |
                (((c >> 2)  & 0x7u) << 6);
            return mk_i(imm, /*x2*/2, 0x3, rd, 0x07);
        }
        case 0x3: {
            /* C.FLWSP (RV32): flw rd, uimm(x2), C.LWSP's layout */
            uint32_t rd = (c >> 7) & 0x1Fu;
            uint32_t imm =
                (((c >> 12) & 0x1u) << 5) |
                (((c >> 4)  & 0x7u) << 2) |
                (((c >> 2)  & 0x3u) << 6);
            return mk_i(imm, /*x2*/2, 0x2, rd, 0x07);
        }
        case 0x5: {
            /* C.FSDSP: fsd rs2, uimm(x2), uimm[5:3]=c[12:10], uimm[8:6]=c[9:7] */
            uint32_t rs2 = (c >> 2) & 0x1Fu;
            uint32_t imm = (((c >> 10) & 0x7u) << 3) | (((c >> 7) & 0x7u) << 6);
            return mk_s(imm, rs2, /*x2*/2, 0x3, 0x27);
        }
        case 0x7: {
            /* C.FSWSP (RV32): fsw rs2, uimm(x2), C.SWSP's layout */
            uint32_t rs2 = (c >> 2) & 0x1Fu;
            uint32_t imm = (((c >> 9) & 0xFu) << 2) | (((c >> 7) & 0x3u) << 6);
            return mk_s(imm, rs2, /*x2*/2, 0x2, 0x27);
        }
        default:
            return 0;
        }
    }
}

/* ============================================================
 *  Instruction execution
 *
 *  Outer switch on the 7-bit major opcode. Nested switches on
 *  funct3 / funct7 where needed. Each handler:
 *    - reads operands from cpu->regs / instruction bits
 *    - computes the result
 *    - writes cpu->regs[rd] (writes to x0 are squashed by step_once)
 *    - advances cpu->pc by insn_size
 *
 *  Returns true on success, false on trap (with trap state set).
 * ============================================================ */

static bool execute_one(VmCpu *cpu, uint32_t insn, uint32_t insn_size) {
    /* Compressed instructions are expanded in place before the
     * main decode. After this block, insn is always the 32-bit
     * encoding; insn_size remains 2 so PC advances by 2 bytes. */
    if (insn_size == 2) {
        uint32_t expanded = expand_compressed((uint16_t)insn);
        if (expanded == 0) {
            cpu->trap_cause = TRAP_ILLEGAL_INSTR;
            cpu->trap_pc    = cpu->pc;
            cpu->trap_insn  = insn;
            return false;
        }
        insn = expanded;
    }

    uint32_t op  = opcode_of(insn);
    uint32_t rd  = rd_of(insn);
    uint32_t rs1 = rs1_of(insn);
    uint32_t rs2 = rs2_of(insn);
    uint32_t f3  = funct3_of(insn);
    uint32_t f7  = funct7_of(insn);

    switch (op) {

    /* ============================================================
     *  OP-IMM (0x13) — register-immediate ALU
     * ============================================================ */
    case 0x13: {
        uint32_t a = cpu->regs[rs1];
        int32_t  imm = imm_i(insn);
        uint32_t uimm = (uint32_t)imm;
        uint32_t result = 0;

        switch (f3) {
        case 0x0: /* ADDI */
            result = a + uimm;
            break;
        case 0x2: /* SLTI (signed compare) */
            result = ((int32_t)a < imm) ? 1u : 0u;
            break;
        case 0x3: /* SLTIU (unsigned compare); SLTIU rd, rs1, 1
                   * is the canonical "set if zero" idiom */
            result = (a < uimm) ? 1u : 0u;
            break;
        case 0x4: /* XORI */
            result = a ^ uimm;
            break;
        case 0x6: /* ORI */
            result = a | uimm;
            break;
        case 0x7: /* ANDI */
            result = a & uimm;
            break;
        case 0x1: /* SLLI — funct7 must be 0 */
            if (f7 != 0x00) goto illegal;
            result = a << shamt_of(insn);
            break;
        case 0x5: /* SRLI / SRAI — funct7 distinguishes */
            if (f7 == 0x00) {
                result = a >> shamt_of(insn);     /* SRLI: logical */
            } else if (f7 == 0x20) {
                result = sra32(a, shamt_of(insn)); /* SRAI: arithmetic */
            } else {
                goto illegal;
            }
            break;
        default:
            goto illegal;
        }

        cpu->regs[rd] = result;
        cpu->pc += insn_size;
        return true;
    }

    /* ============================================================
     *  OP (0x33) — register-register ALU
     *
     *  funct7 selects between the base I extension (0x00, 0x20)
     *  and the M extension (0x01). M is checked first so the
     *  existing I-extension switch below stays intact.
     * ============================================================ */
    case 0x33: {
        uint32_t a = cpu->regs[rs1];
        uint32_t b = cpu->regs[rs2];
        uint32_t result = 0;

        /* ====== RV32M ====== */
        if (f7 == 0x01) {
            switch (f3) {
            case 0x0: /* MUL — low 32 bits of 32x32 product */
                result = a * b;
                break;
            case 0x1: { /* MULH — high 32 bits, signed × signed */
                int64_t prod = (int64_t)(int32_t)a * (int64_t)(int32_t)b;
                result = (uint32_t)((uint64_t)prod >> 32);
                break;
            }
            case 0x2: { /* MULHSU — high 32 bits, signed × unsigned */
                int64_t prod = (int64_t)(int32_t)a * (int64_t)(uint32_t)b;
                result = (uint32_t)((uint64_t)prod >> 32);
                break;
            }
            case 0x3: { /* MULHU — high 32 bits, unsigned × unsigned */
                uint64_t prod = (uint64_t)a * (uint64_t)b;
                result = (uint32_t)(prod >> 32);
                break;
            }
            case 0x4: { /* DIV — signed division, truncated toward zero
                         *
                         * Two spec-mandated special cases:
                         *   divisor = 0:               result = -1
                         *   INT32_MIN / -1 overflow:   result = INT32_MIN
                         *
                         * Both are required to NOT trap. C's signed
                         * division would be undefined for the overflow
                         * case and trap for divide-by-zero on many
                         * hosts, so we must guard explicitly. */
                if (b == 0) {
                    result = 0xFFFFFFFFu;
                } else if (a == 0x80000000u && b == 0xFFFFFFFFu) {
                    result = 0x80000000u;
                } else {
                    result = (uint32_t)((int32_t)a / (int32_t)b);
                }
                break;
            }
            case 0x5: /* DIVU — unsigned division
                       *   divisor = 0: result = all ones */
                if (b == 0) {
                    result = 0xFFFFFFFFu;
                } else {
                    result = a / b;
                }
                break;
            case 0x6: { /* REM — signed remainder, sign follows dividend
                         *
                         * Specials:
                         *   divisor = 0:               result = dividend
                         *   INT32_MIN % -1 overflow:   result = 0 */
                if (b == 0) {
                    result = a;
                } else if (a == 0x80000000u && b == 0xFFFFFFFFu) {
                    result = 0;
                } else {
                    result = (uint32_t)((int32_t)a % (int32_t)b);
                }
                break;
            }
            case 0x7: /* REMU — unsigned remainder
                       *   divisor = 0: result = dividend */
                if (b == 0) {
                    result = a;
                } else {
                    result = a % b;
                }
                break;
            default:
                goto illegal;
            }
            cpu->regs[rd] = result;
            cpu->pc += insn_size;
            return true;
        }

        /* ====== RV32I (existing) ====== */
        switch (f3) {
        case 0x0: /* ADD / SUB */
            if (f7 == 0x00)      result = a + b;       /* ADD */
            else if (f7 == 0x20) result = a - b;       /* SUB */
            else goto illegal;
            break;
        case 0x1: /* SLL */
            if (f7 != 0x00) goto illegal;
            result = a << (b & 0x1Fu);
            break;
        case 0x2: /* SLT (signed) */
            if (f7 != 0x00) goto illegal;
            result = ((int32_t)a < (int32_t)b) ? 1u : 0u;
            break;
        case 0x3: /* SLTU (unsigned) */
            if (f7 != 0x00) goto illegal;
            result = (a < b) ? 1u : 0u;
            break;
        case 0x4: /* XOR */
            if (f7 != 0x00) goto illegal;
            result = a ^ b;
            break;
        case 0x5: /* SRL / SRA */
            if (f7 == 0x00)      result = a >> (b & 0x1Fu);
            else if (f7 == 0x20) result = sra32(a, b & 0x1Fu);
            else goto illegal;
            break;
        case 0x6: /* OR */
            if (f7 != 0x00) goto illegal;
            result = a | b;
            break;
        case 0x7: /* AND */
            if (f7 != 0x00) goto illegal;
            result = a & b;
            break;
        default:
            goto illegal;
        }

        cpu->regs[rd] = result;
        cpu->pc += insn_size;
        return true;
    }

    /* ============================================================
     *  LUI (0x37) — load upper immediate
     *  AUIPC (0x17) — add upper immediate to PC
     * ============================================================ */
    case 0x37: /* LUI */
        cpu->regs[rd] = (uint32_t)imm_u(insn);
        cpu->pc += insn_size;
        return true;

    case 0x17: /* AUIPC */
        cpu->regs[rd] = cpu->pc + (uint32_t)imm_u(insn);
        cpu->pc += insn_size;
        return true;

    /* ============================================================
     *  LOAD (0x03) — LB/LH/LW/LBU/LHU
     *
     *  Address = rs1 + imm_i. The width and signedness of the
     *  result depends on funct3.
     * ============================================================ */
    case 0x03: {
        uint32_t addr = cpu->regs[rs1] + (uint32_t)imm_i(insn);
        uint32_t result = 0;

        switch (f3) {
        case 0x0: { /* LB: 8-bit, sign-extended */
            const uint8_t *p = xlat_read(cpu, addr, 1, TRAP_LOAD_FAULT);
            if (!p) return false;
            result = (uint32_t)(int32_t)(int8_t)*p;
            break;
        }
        case 0x1: { /* LH: 16-bit, sign-extended; needs 2-byte align */
            if (addr & 0x1u) {
                cpu->trap_cause = TRAP_LOAD_MISALIGNED;
                cpu->trap_pc    = cpu->pc;
                cpu->trap_addr  = addr;
                return false;
            }
            const uint8_t *p = xlat_read(cpu, addr, 2, TRAP_LOAD_FAULT);
            if (!p) return false;
            uint16_t v;
            memcpy(&v, p, 2);
            result = (uint32_t)(int32_t)(int16_t)v;
            break;
        }
        case 0x2: { /* LW: 32-bit; needs 4-byte align */
            if (addr & 0x3u) {
                cpu->trap_cause = TRAP_LOAD_MISALIGNED;
                cpu->trap_pc    = cpu->pc;
                cpu->trap_addr  = addr;
                return false;
            }
            const uint8_t *p = xlat_read(cpu, addr, 4, TRAP_LOAD_FAULT);
            if (!p) return false;
            memcpy(&result, p, 4);
            break;
        }
        case 0x4: { /* LBU: 8-bit, zero-extended */
            const uint8_t *p = xlat_read(cpu, addr, 1, TRAP_LOAD_FAULT);
            if (!p) return false;
            result = (uint32_t)*p;
            break;
        }
        case 0x5: { /* LHU: 16-bit, zero-extended; needs 2-byte align */
            if (addr & 0x1u) {
                cpu->trap_cause = TRAP_LOAD_MISALIGNED;
                cpu->trap_pc    = cpu->pc;
                cpu->trap_addr  = addr;
                return false;
            }
            const uint8_t *p = xlat_read(cpu, addr, 2, TRAP_LOAD_FAULT);
            if (!p) return false;
            uint16_t v;
            memcpy(&v, p, 2);
            result = (uint32_t)v;
            break;
        }
        default:
            goto illegal;
        }

        cpu->regs[rd] = result;
        cpu->pc += insn_size;
        return true;
    }

    /* ============================================================
     *  STORE (0x23) — SB/SH/SW
     *
     *  Address = rs1 + imm_s. Value to store is the low N bits
     *  of rs2.
     * ============================================================ */
    case 0x23: {
        uint32_t addr = cpu->regs[rs1] + (uint32_t)imm_s(insn);
        uint32_t value = cpu->regs[rs2];

        switch (f3) {
        case 0x0: { /* SB: low 8 bits */
            uint8_t *p = xlat_write(cpu, addr, 1);
            if (!p) return false;
            *p = (uint8_t)(value & 0xFFu);
            break;
        }
        case 0x1: { /* SH: low 16 bits; needs 2-byte align */
            if (addr & 0x1u) {
                cpu->trap_cause = TRAP_STORE_MISALIGNED;
                cpu->trap_pc    = cpu->pc;
                cpu->trap_addr  = addr;
                return false;
            }
            uint8_t *p = xlat_write(cpu, addr, 2);
            if (!p) return false;
            uint16_t v = (uint16_t)(value & 0xFFFFu);
            memcpy(p, &v, 2);
            break;
        }
        case 0x2: { /* SW: full 32 bits; needs 4-byte align */
            if (addr & 0x3u) {
                cpu->trap_cause = TRAP_STORE_MISALIGNED;
                cpu->trap_pc    = cpu->pc;
                cpu->trap_addr  = addr;
                return false;
            }
            uint8_t *p = xlat_write(cpu, addr, 4);
            if (!p) return false;
            memcpy(p, &value, 4);
            break;
        }
        default:
            goto illegal;
        }

        cpu->pc += insn_size;
        return true;
    }

    /* ============================================================
     *  BRANCH (0x63) — BEQ/BNE/BLT/BGE/BLTU/BGEU
     *
     *  If condition true: pc += imm_b. Else: pc += insn_size.
     *  Branch targets are 2-byte aligned by encoding (imm[0]=0).
     * ============================================================ */
    case 0x63: {
        uint32_t a = cpu->regs[rs1];
        uint32_t b = cpu->regs[rs2];
        bool take = false;

        switch (f3) {
        case 0x0: take = (a == b);                                 break; /* BEQ  */
        case 0x1: take = (a != b);                                 break; /* BNE  */
        case 0x4: take = ((int32_t)a <  (int32_t)b);               break; /* BLT  */
        case 0x5: take = ((int32_t)a >= (int32_t)b);               break; /* BGE  */
        case 0x6: take = (a <  b);                                 break; /* BLTU */
        case 0x7: take = (a >= b);                                 break; /* BGEU */
        default:  goto illegal;
        }

        if (take) {
            cpu->pc = cpu->pc + (uint32_t)imm_b(insn);
        } else {
            cpu->pc += insn_size;
        }
        return true;
    }

    /* ============================================================
     *  JAL (0x6F) — jump and link
     *
     *  rd = pc + insn_size (return address)
     *  pc = pc + imm_j     (target)
     *
     *  Targets are 2-byte aligned by encoding.
     * ============================================================ */
    case 0x6F: {
        uint32_t link = cpu->pc + insn_size;
        uint32_t target = cpu->pc + (uint32_t)imm_j(insn);
        cpu->regs[rd] = link;
        cpu->pc = target;
        return true;
    }

    /* ============================================================
     *  JALR (0x67) — jump and link register
     *
     *  rd = pc + insn_size
     *  pc = (rs1 + imm_i) & ~1  (low bit cleared per spec)
     *
     *  Reading rs1 BEFORE writing rd matters when rd == rs1.
     * ============================================================ */
    case 0x67: {
        if (f3 != 0x0) goto illegal;
        uint32_t link = cpu->pc + insn_size;
        uint32_t target = (cpu->regs[rs1] + (uint32_t)imm_i(insn)) & ~1u;
        cpu->regs[rd] = link;
        cpu->pc = target;
        return true;
    }

    /* ============================================================
     *  LOAD-FP (0x07) — FLW, FLD; STORE-FP (0x27) — FSW, FSD
     *
     *  A single is NaN-boxed into its 64-bit register; FSW stores the
     *  register's low half whatever it holds. Both widths need only
     *  4-byte alignment (RISC-V lets an implementation allow more).
     * ============================================================ */
    case 0x07:
    case 0x27: {
        if (f3 != 0x2 && f3 != 0x3) goto illegal;
        uint32_t size = f3 == 0x2 ? 4u : 8u;
        if (op == 0x07) {
            uint32_t addr = cpu->regs[rs1] + (uint32_t)imm_i(insn);
            if (addr & 0x3u) {
                cpu->trap_cause = TRAP_LOAD_MISALIGNED;
                cpu->trap_pc    = cpu->pc;
                cpu->trap_addr  = addr;
                return false;
            }
            const uint8_t *p = xlat_read(cpu, addr, size, TRAP_LOAD_FAULT);
            if (!p) return false;
            if (size == 4) {
                uint32_t v;
                memcpy(&v, p, 4);
                cpu->fregs[rd] = fpu_box(v);
            } else {
                memcpy(&cpu->fregs[rd], p, 8);
            }
        } else {
            uint32_t addr = cpu->regs[rs1] + (uint32_t)imm_s(insn);
            if (addr & 0x3u) {
                cpu->trap_cause = TRAP_STORE_MISALIGNED;
                cpu->trap_pc    = cpu->pc;
                cpu->trap_addr  = addr;
                return false;
            }
            uint8_t *p = xlat_write(cpu, addr, size);
            if (!p) return false;
            memcpy(p, &cpu->fregs[rs2], size);   /* little-endian: the low half first */
        }
        cpu->pc += insn_size;
        return true;
    }

    /* ============================================================
     *  OP-FP (0x53), FMADD (0x43), FMSUB (0x47), FNMSUB (0x4B),
     *  FNMADD (0x4F) — vm_fpu.c
     * ============================================================ */
    case 0x43:
    case 0x47:
    case 0x4B:
    case 0x4F:
    case 0x53:
        return vm_fpu_execute(cpu, insn, insn_size);

    /* ============================================================
     *  MISC-MEM (0x0F) — FENCE, FENCE.I
     *
     *  Single-hart VM with no real memory model: both are nops.
     *  The bit fields (pred/succ for FENCE) are accepted as hints
     *  but not validated.
     * ============================================================ */
    case 0x0F:
        if (f3 != 0x0 && f3 != 0x1) goto illegal;
        cpu->pc += insn_size;
        return true;

    /* ============================================================
     *  SYSTEM (0x73) — ECALL, EBREAK, CSR*
     * ============================================================ */
    case 0x73: {
        if (f3 == 0x0) {
            /* ECALL / EBREAK distinguished by the imm field. */
            uint32_t imm = (insn >> 20) & 0xFFFu;

            /* Other bits of insn beyond rs1 and rd must be 0 too;
             * we don't strictly enforce, matching liberal-decode
             * spirit. */
            if (imm == 0x000) {
                /* ECALL — advance PC past the instruction so the
                 * host's ECALL handler returns to the instruction
                 * AFTER the ecall, then trap with ECALL cause. */
                cpu->pc += insn_size;
                cpu->trap_cause = TRAP_ECALL;
                cpu->trap_pc    = cpu->pc - insn_size;
                return false;
            }
            if (imm == 0x001) {
                /* EBREAK — do NOT advance PC. The debugger needs
                 * PC to point at the ebreak so it can replace it
                 * with the original instruction and re-execute. */
                cpu->trap_cause = TRAP_BREAKPOINT;
                cpu->trap_pc    = cpu->pc;
                cpu->trap_insn  = insn;
                return false;
            }
            goto illegal;
        }

        /* CSR access. funct3 selects op + immediate-vs-register.
         *
         * CSRRW/RS/RC use rs1 as the value source.
         * CSRRWI/RSI/RCI use the rs1 field as a 5-bit unsigned
         * immediate.
         *
         * Implementation order: read old value, compute new value,
         * write rd FIRST, then update CSR. (The read-then-write
         * order matters in theory; in our shim where writes are
         * no-ops it doesn't, but doing it the spec way keeps the
         * code honest if we ever implement a writable CSR.) */
        uint32_t csr = (insn >> 20) & 0xFFFu;
        uint32_t source;
        bool use_imm = (f3 & 0x4u) != 0;
        if (use_imm) {
            source = rs1;   /* the rs1 field IS the immediate */
        } else {
            source = cpu->regs[rs1];
        }

        uint32_t old_value = csr_read(cpu, csr);
        uint32_t new_value = old_value;
        bool do_write = true;

        switch (f3 & 0x3u) {
        case 0x1: /* CSRRW / CSRRWI: replace */
            new_value = source;
            break;
        case 0x2: /* CSRRS / CSRRSI: set bits */
            new_value = old_value | source;
            /* Spec: CSRRS with rs1=x0 (or CSRRSI with uimm=0) does
             * NOT write the CSR. Important for CSRs with side
             * effects on write — none of ours, but be faithful. */
            if (source == 0) do_write = false;
            break;
        case 0x3: /* CSRRC / CSRRCI: clear bits */
            new_value = old_value & ~source;
            if (source == 0) do_write = false;
            break;
        default:
            goto illegal;   /* funct3 == 0x4 — invalid */
        }

        /* Write rd first (in case rd == something that csr_write
         * might affect — it doesn't today, but be safe). */
        cpu->regs[rd] = old_value;
        if (do_write) csr_write(cpu, csr, new_value);

        cpu->pc += insn_size;
        return true;
    }

    default:
        goto illegal;
    }

illegal:
    cpu->trap_cause = TRAP_ILLEGAL_INSTR;
    cpu->trap_pc    = cpu->pc;
    cpu->trap_insn  = insn;
    return false;
}

/* ============================================================
 *  The block cache
 *
 *  Decoding is most of an instruction's cost: a compressed one is
 *  expanded first, then the opcode, funct3 and funct7 each pick a
 *  branch, and the immediate is reassembled from its scattered bits.
 *  So the common instructions are decoded once, into a flat operation
 *  and the fields it needs, and kept.
 *
 *  They're kept by basic block: a run of instructions from one PC to
 *  the first branch, jump, or instruction the table leaves to
 *  execute_one (or 32 instructions, or the code region's end). Its
 *  operations sit in a row, so the interpreter goes from one to the
 *  next with no fetch, no lookup and no budget check: those happen
 *  once a block. A block is found by its PC through a hash table;
 *  an operation's destination register x0 is decoded as 32
 *  (VmCpu's regs[32]), so x0 needs no zeroing after every instruction.
 *
 *  Blocks come only from the code region, which the guest can't write,
 *  so they can't go stale while a VM runs. Code that changes under one
 *  is the host's doing (a program loaded where another was):
 *  vm_code_changed() throws them all away, and vm_init, vm_reset and
 *  the loader call it. The key is the code region's base and the PC,
 *  and each entry checks its first instruction's first halfword too,
 *  as a cheap net under that. Code anywhere else (the slow path's
 *  fetch reads any region) runs through execute_one, an instruction at
 *  a time, as does whatever's left of a budget too short for a block.
 *
 *  What the table doesn't speed up (CSRs, FENCE, ECALL, EBREAK, and
 *  anything illegal) decodes to DOP_SLOW, which runs execute_one as
 *  before: one implementation of those, and of every trap's details.
 *
 *  One cache for every VM, so the cooperative scheduler only: under
 *  the preemptive one, VMs step on threads of their own, and a block
 *  half-built when one was preempted would run the wrong instructions.
 *  VM_DECODE_CACHE_BITS 0 turns it off.
 * ============================================================ */

#ifndef VM_DECODE_CACHE_BITS
#  if GARBAGE_SCHED_MODE == GARBAGE_SCHED_COOPERATIVE && GARBAGE_HOSTED
#    define VM_DECODE_CACHE_BITS 13      /* a PC: 8192 operations, CoreMark's all */
#  elif GARBAGE_SCHED_MODE == GARBAGE_SCHED_COOPERATIVE
#    define VM_DECODE_CACHE_BITS 10      /* 1024 operations and 192 blocks: 12 KB */
#  else
#    define VM_DECODE_CACHE_BITS 0
#  endif
#endif

#if VM_DECODE_CACHE_BITS > 0

/* The F and D extensions' common instructions in the table too (loads,
 * stores, arithmetic, fused multiply-adds, sign injection); 0 leaves
 * them all to execute_one. */
#ifndef VM_FPU_FAST_PATH
#  define VM_FPU_FAST_PATH 1
#endif

typedef struct {
    const uint8_t *code;                 /* the key: the code region's base, and the PC */
    uint32_t pc;
    uint16_t lo;                         /* the first instruction's first halfword */
    uint16_t start;                      /* its operations: g_vmblk_ops[start..], then a DOP_END */
    uint8_t  n;                          /* how many: one an instruction */
#if VM_JIT
    uint8_t      native_n;               /* its translation's, which goes on past the block's end */
    uint16_t     runs;                   /* how often it ran, untranslated: it's translated at VMBLK_HOT */
    VmJitBlockFn native;                 /* its translation (vm_jit_t2.c), or NULL */
#endif
} Block;

#define VMBLK_HOT 64u                    /* rarely run code isn't worth the translating, nor the room */
#define VMBLK_JOIN 16u                   /* a path this long ends where another translation starts */

#define VMBLK_OPS      (1u << VM_DECODE_CACHE_BITS)
#define VMBLK_MAX      32u               /* instructions a block, at most */
#define VMBLK_IDX_BITS (VM_DECODE_CACHE_BITS - 2)
#define VMBLK_IDX      (1u << VMBLK_IDX_BITS)
#define VMBLK_FULL     (VMBLK_IDX - VMBLK_IDX / 4u)     /* blocks at most: a search soon finds an empty entry */
#define VMBLK_HOME(pc) (&g_vmblk_index[(((pc) >> 1) * 0x9E3779B1u) >> (32 - VMBLK_IDX_BITS)])
#if VM_DECODE_CACHE_BITS < 7 || VM_DECODE_CACHE_BITS > 16
#  error "VM_DECODE_CACHE_BITS: 0 (off), or 7 to 16"
#endif
/* Bumped whenever some VM's code may have changed; the block cache
 * (run_cached) starts over when it sees a new value. */
static uint32_t g_code_gen;

void vm_code_changed(void) { g_code_gen++; }

static Decoded  g_vmblk_ops[VMBLK_OPS];  /* the blocks' operations, in the order they were decoded */
/* Each block at the first entry free (code NULL) from its PC's home on,
 * when it was built: none ever goes but all at once, so a search from
 * there finds it, or an empty entry, and no block pushes out another. */
static Block    g_vmblk_index[VMBLK_IDX];
static uint32_t g_vmblk_used, g_vmblk_blocks, g_vmblk_gen;

/* Fills *d from raw: the same reading of the bits as execute_one, which
 * any form it doesn't list (or rejects) is left to. */
#if defined(__GNUC__)
__attribute__((always_inline))          /* in the block builder: it decodes a lot when blocks come and go */
#endif
static inline void decode(Decoded *d, uint32_t raw, uint32_t size) {
    static const uint8_t k_op_imm[8] = { DOP_ADDI, 0, DOP_SLTI, DOP_SLTIU, DOP_XORI, 0, DOP_ORI, DOP_ANDI };
    static const uint8_t k_op_i[8]   = { 0, DOP_SLL, DOP_SLT, DOP_SLTU, DOP_XOR, DOP_SRL, DOP_OR, DOP_AND };
    static const uint8_t k_op_m[8]   = { DOP_MUL, DOP_MULH, DOP_MULHSU, DOP_MULHU,
                                         DOP_DIV, DOP_DIVU, DOP_REM, DOP_REMU };
    static const uint8_t k_load[8]   = { DOP_LB, DOP_LH, DOP_LW, 0, DOP_LBU, DOP_LHU, 0, 0 };
    static const uint8_t k_store[8]  = { DOP_SB, DOP_SH, DOP_SW, 0, 0, 0, 0, 0 };
    static const uint8_t k_branch[8] = { DOP_BEQ, DOP_BNE, 0, 0, DOP_BLT, DOP_BGE, DOP_BLTU, DOP_BGEU };

    uint32_t insn = raw;
    d->op  = DOP_SLOW;
    d->imm = (int32_t)raw;
    d->len = (uint8_t)size;
    d->rd  = d->rs1 = d->rs2 = 0;
    if (size == 2) {
        insn = expand_compressed((uint16_t)raw);
        if (insn == 0) return;
    }
    uint32_t f3 = funct3_of(insn), f7 = funct7_of(insn);
    uint8_t  op = DOP_SLOW;
    int32_t  imm = 0;
    switch (opcode_of(insn)) {
    case 0x13:
        imm = imm_i(insn);
        if (f3 == 0x1) {
            if (f7 == 0x00) { op = DOP_SLLI; imm = (int32_t)shamt_of(insn); }
        } else if (f3 == 0x5) {
            if (f7 == 0x00)      { op = DOP_SRLI; imm = (int32_t)shamt_of(insn); }
            else if (f7 == 0x20) { op = DOP_SRAI; imm = (int32_t)shamt_of(insn); }
        } else {
            op = k_op_imm[f3];
        }
        break;
    case 0x33:
        if (f7 == 0x01)                     op = k_op_m[f3];
        else if (f7 == 0x20 && f3 == 0x0)   op = DOP_SUB;
        else if (f7 == 0x20 && f3 == 0x5)   op = DOP_SRA;
        else if (f7 == 0x00)                op = f3 == 0x0 ? DOP_ADD : k_op_i[f3];
        break;
    case 0x37: op = DOP_LUI;   imm = imm_u(insn); break;
    case 0x17: op = DOP_AUIPC; imm = imm_u(insn); break;
    case 0x03: op = k_load[f3];   imm = imm_i(insn); break;
    case 0x23: op = k_store[f3];  imm = imm_s(insn); break;
    case 0x63: op = k_branch[f3]; imm = imm_b(insn); break;
    case 0x6F: op = DOP_JAL;      imm = imm_j(insn); break;
    case 0x67: if (f3 == 0x0) { op = DOP_JALR; imm = imm_i(insn); } break;
#if VM_FPU_FAST_PATH
    case 0x07:
        if (f3 == 0x2 || f3 == 0x3) { op = f3 == 0x2 ? DOP_FLW : DOP_FLD; imm = imm_i(insn); }
        break;
    case 0x27:
        if (f3 == 0x2 || f3 == 0x3) { op = f3 == 0x2 ? DOP_FSW : DOP_FSD; imm = imm_s(insn); }
        break;
    case 0x53:
        if ((f7 & 3u) > 1) break;
        if ((f7 >> 2) <= 0x03) {
            op = (uint8_t)(((f7 & 1u) ? DOP_FADD_D : DOP_FADD_S) + (f7 >> 2));
            imm = (int32_t)f3;
        } else if ((f7 >> 2) == 0x04 && f3 <= 2) {
            op = (f7 & 1u) ? DOP_FSGNJ_D : DOP_FSGNJ_S;
            imm = (int32_t)f3;
        } else if ((f7 >> 2) == 0x14 && f3 <= 2) {
            op = (f7 & 1u) ? DOP_FCMP_D : DOP_FCMP_S;
            imm = (int32_t)f3;
        } else if ((f7 >> 2) == 0x18 && rs2_of(insn) <= 1) {
            op = (f7 & 1u) ? DOP_FCVT_W_D : DOP_FCVT_W_S;
            imm = (int32_t)(f3 | (rs2_of(insn) << 8));
        } else if ((f7 >> 2) == 0x1A && rs2_of(insn) <= 1) {
            op = (f7 & 1u) ? DOP_FCVT_D_W : DOP_FCVT_S_W;
            imm = (int32_t)(f3 | (rs2_of(insn) << 8));
        } else if (f7 == 0x70 && f3 == 0 && rs2_of(insn) == 0) {
            op = DOP_FMV_X_W;
        } else if (f7 == 0x78 && f3 == 0 && rs2_of(insn) == 0) {
            op = DOP_FMV_W_X;
        }
        break;
    case 0x43: case 0x47: case 0x4B: case 0x4F:
        if ((f7 & 3u) > 1) break;
        op = (uint8_t)(DOP_FMADD_S + ((opcode_of(insn) - 0x43u) >> 2) + 4u * (f7 & 1u));
        imm = (int32_t)(f3 | ((insn >> 27) << 8));
        break;
#endif
    default: break;
    }
    d->op  = op;
    d->imm = op == DOP_SLOW ? (int32_t)raw : imm;
    d->rd  = (uint8_t)rd_of(insn);
    if (d->rd == 0 && op != DOP_SLOW && op < DOP_FLW) d->rd = 32;   /* x0's writes go to regs[32] */
    d->rs1 = (uint8_t)rs1_of(insn);
    d->rs2 = (uint8_t)rs2_of(insn);
}

static inline bool access_fault(VmCpu *cpu, uint32_t addr, VmTrapCause cause) {
    cpu->trap_cause = cause;
    cpu->trap_pc    = cpu->pc;
    cpu->trap_addr  = addr;
    return false;
}

#if VM_FPU_FAST_PATH
/* The F and D instructions the table decodes, out of line: inlined in
 * run_cached, their handlers slowed the integer ones down by a tenth on
 * the Cortex-M7 (a bigger loop, and its registers spread thinner).
 * The slow path's handler calls it, in execute_one's place and with
 * execute_one's contract: true if retired (cpu->pc moved), false at a
 * trap. An rm that resolves to no valid rounding mode goes to
 * execute_one, which makes it an illegal instruction. */
static int fp_dop_(VmCpu *cpu, const Decoded *d, uint32_t a);

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static bool fp_dop(VmCpu *cpu, const Decoded *d) {
    int r = fp_dop_(cpu, d, cpu->regs[d->rs1]);
    if (r > 0) { cpu->pc += d->len; return true; }
    if (r == 0) return false;
    uint32_t insn, size;                       /* rare: fetched again, for execute_one */
    if (!fetch_instruction(cpu, &insn, &size)) return false;
    return execute_one(cpu, insn, size);
}

static int fp_dop_(VmCpu *cpu, const Decoded *d, uint32_t a) {
    uint64_t *const fr = cpu->fregs;
    const uint32_t imm = (uint32_t)d->imm, rd = d->rd;
    const uint32_t S = 0x80000000u;
    const uint64_t D = 0x8000000000000000ull;
    uint32_t rm = imm & 7u;
    if ((d->op >= DOP_FADD_S && d->op <= DOP_FNMADD_D) || (d->op >= DOP_FCVT_W_S && d->op <= DOP_FCVT_D_W)) {
        if (rm == RM_DYN) rm = VM_FRM(cpu);
        if (rm > RM_RMM) return -1;
    }
#define S1 fpu_unbox(fr[d->rs1])
#define S2 fpu_unbox(fr[d->rs2])
#define S3 fpu_unbox(fr[imm >> 8])
    switch (d->op) {
    case DOP_FLW: case DOP_FLD: {
        uint32_t addr = a + imm, size = d->op == DOP_FLW ? 4u : 8u;
        if (addr & 0x3u) return access_fault(cpu, addr, TRAP_LOAD_MISALIGNED);
        const uint8_t *p = xlat_read(cpu, addr, size, TRAP_LOAD_FAULT);
        if (!p) return 0;
        if (size == 4) {
            uint32_t v;
            memcpy(&v, p, 4);
            fr[rd] = fpu_box(v);
        } else {
            memcpy(&fr[rd], p, 8);
        }
        return 1;
    }
    case DOP_FSW: case DOP_FSD: {
        uint32_t addr = a + imm, size = d->op == DOP_FSW ? 4u : 8u;
        if (addr & 0x3u) return access_fault(cpu, addr, TRAP_STORE_MISALIGNED);
        uint8_t *p = xlat_write(cpu, addr, size);
        if (!p) return 0;
        memcpy(p, &fr[d->rs2], size);          /* FSW: the low half (little-endian) */
        return 1;
    }
    case DOP_FADD_S: case DOP_FSUB_S: case DOP_FMUL_S: case DOP_FDIV_S:
        fr[rd] = fpu_box(fpu_op_s(cpu, d->op - DOP_FADD_S, S1, S2, rm));
        cpu->flops_retired++;
        return 1;
    case DOP_FADD_D: case DOP_FSUB_D: case DOP_FMUL_D: case DOP_FDIV_D:
        fr[rd] = fpu_op_d(cpu, d->op - DOP_FADD_D, fr[d->rs1], fr[d->rs2], rm);
        cpu->flops_retired++;
        return 1;
    case DOP_FMADD_S:  fr[rd] = fpu_box(fpu_fma_s(cpu, S1, S2, S3, rm));         break;
    case DOP_FMSUB_S:  fr[rd] = fpu_box(fpu_fma_s(cpu, S1, S2, S3 ^ S, rm));     break;
    case DOP_FNMSUB_S: fr[rd] = fpu_box(fpu_fma_s(cpu, S1 ^ S, S2, S3, rm));     break;
    case DOP_FNMADD_S: fr[rd] = fpu_box(fpu_fma_s(cpu, S1 ^ S, S2, S3 ^ S, rm)); break;
    case DOP_FMADD_D:  fr[rd] = fpu_fma_d(cpu, fr[d->rs1], fr[d->rs2], fr[imm >> 8], rm);             break;
    case DOP_FMSUB_D:  fr[rd] = fpu_fma_d(cpu, fr[d->rs1], fr[d->rs2], fr[imm >> 8] ^ D, rm);         break;
    case DOP_FNMSUB_D: fr[rd] = fpu_fma_d(cpu, fr[d->rs1] ^ D, fr[d->rs2], fr[imm >> 8], rm);         break;
    case DOP_FNMADD_D: fr[rd] = fpu_fma_d(cpu, fr[d->rs1] ^ D, fr[d->rs2], fr[imm >> 8] ^ D, rm);     break;
    case DOP_FSGNJ_S: {                        /* FSGNJ, FSGNJN, FSGNJX: fmv.s, fneg.s, fabs.s */
        uint32_t A = S1, B = S2;
        uint32_t sb = imm == 0 ? (B & S) : imm == 1 ? (~B & S) : ((A ^ B) & S);
        fr[rd] = fpu_box((A & ~S) | sb);
        return 1;
    }
    case DOP_FSGNJ_D: {                        /* fmv.d, fneg.d, fabs.d */
        uint64_t A = fr[d->rs1], B = fr[d->rs2];
        uint64_t sb = imm == 0 ? (B & D) : imm == 1 ? (~B & D) : ((A ^ B) & D);
        fr[rd] = (A & ~D) | sb;
        return 1;
    }
    case DOP_FCMP_S: case DOP_FCMP_D: {
        /* Ordered values compare as integers: sign and magnitude made
         * into one unsigned order, -0 equal to +0. A NaN (and its
         * flags) is vm_fpu.c's. */
        uint64_t A, B, mag, sbit;
        if (d->op == DOP_FCMP_S) { A = S1; B = S2; mag = 0x7FFFFFFFu; sbit = S; }
        else                     { A = fr[d->rs1]; B = fr[d->rs2]; mag = ~D; sbit = D; }
        uint64_t inf = d->op == DOP_FCMP_S ? 0x7F800000u : 0x7FF0000000000000ull;
        if ((A & mag) > inf || (B & mag) > inf) return -1;
        uint32_t r;
        if (!((A | B) & mag)) {
            r = imm != 1;                      /* both zeros: equal */
        } else {
            uint64_t ka = (A & sbit) ? ~A & (sbit | mag) : A | sbit;
            uint64_t kb = (B & sbit) ? ~B & (sbit | mag) : B | sbit;
            r = imm == 0 ? ka <= kb : imm == 1 ? ka < kb : ka == kb;
        }
        cpu->regs[rd] = r;
        return 1;
    }
    /* The conversions to and from integers that are exact, and C's
     * truncation, in integer arithmetic: no host FPU, so no flags but
     * the ones set here. The rest is vm_fpu.c's. */
    case DOP_FCVT_D_W: case DOP_FCVT_S_W: {
        uint32_t v = cpu->regs[d->rs1];
        uint32_t neg = !(imm >> 8) && (v & 0x80000000u);
        uint32_t mag = neg ? 0u - v : v;
        if (d->op == DOP_FCVT_S_W && mag > 0x01000000u) return -1;   /* may round */
        if (!mag) { fr[rd] = d->op == DOP_FCVT_S_W ? fpu_box(0) : 0; return 1; }
        int pos = 31 - __builtin_clz(mag);
        if (d->op == DOP_FCVT_D_W) {
            fr[rd] = ((uint64_t)neg << 63) | ((uint64_t)(1023 + pos) << 52) |
                     (((uint64_t)mag << (52 - pos)) & 0x000FFFFFFFFFFFFFull);
        } else {
            uint32_t frac = pos <= 23 ? mag << (23 - pos) : mag >> (pos - 23);
            fr[rd] = fpu_box((neg << 31) | ((uint32_t)(127 + pos) << 23) | (frac & 0x007FFFFFu));
        }
        return 1;
    }
    case DOP_FCVT_W_S: case DOP_FCVT_W_D: {
        if (rm != RM_RTZ) return -1;
        uint64_t frac;
        int e, neg;
        if (d->op == DOP_FCVT_W_S) {
            uint32_t b = S1;
            if ((b & 0x7FFFFFFFu) >= 0x4F000000u) return -1;   /* |x| >= 2^31, inf, NaN */
            neg = (int)(b >> 31);
            e = (int)((b >> 23) & 0xFFu) - 127;
            frac = (b & 0x007FFFFFu) | (e > -127 ? 0x00800000u : 0u);
            e -= 23;                                            /* x = frac * 2^e */
            if (e == -150) e = -149;                            /* a subnormal's exponent */
        } else {
            uint64_t b = fr[d->rs1];
            if ((b & ~D) >= 0x41E0000000000000ull) return -1;  /* |x| >= 2^31 */
            neg = (int)(b >> 63);
            e = (int)((b >> 52) & 0x7FFu) - 1023;
            frac = (b & 0x000FFFFFFFFFFFFFull) | (e > -1023 ? 0x0010000000000000ull : 0u);
            e -= 52;
            if (e == -1075) e = -1074;
        }
        uint32_t mag;
        bool inexact;
        if (e >= 0)        { mag = (uint32_t)(frac << e); inexact = false; }
        else if (e > -64)  { mag = (uint32_t)(frac >> -e); inexact = (frac & ((1ull << -e) - 1)) != 0; }
        else               { mag = 0; inexact = frac != 0; }
        if ((imm >> 8) && neg && (mag || inexact)) return -1;   /* unsigned, below 0 */
        if (inexact) cpu->fcsr |= FF_NX;
        cpu->regs[rd] = neg ? 0u - mag : mag;
        return 1;
    }
    case DOP_FMV_X_W: cpu->regs[rd] = (uint32_t)fr[d->rs1]; return 1;   /* the raw low half */
    default:          fr[rd] = fpu_box(cpu->regs[d->rs1]); return 1;    /* DOP_FMV_W_X */
    }
#undef S1
#undef S2
#undef S3
    cpu->flops_retired += 2;                   /* the fused multiply-adds */
    return 1;
}
#endif

/* vm_step's loop with the block cache: execute_one's semantics, traps
 * included, for the decoded instructions, and execute_one itself for
 * the rest. Runs up to budget instructions (or, not exact, to the last
 * block's start that fits, a few short); *out_steps says how many
 * retired. True if the budget ran out, false at a trap (ECALL
 * included), with cpu->trap_cause set.
 *
 * The PC, the code region and the retired count live in locals, and
 * reach *cpu only where something reads them there: before an access
 * that can fault (the trap records cpu->pc), around execute_one, and
 * at the end. Kept in *cpu, every write to a guest register (a
 * uint32_t, as the PC is) would make the compiler reload them. */
/* GCC and clang take a label's address (&&label): each handler then
 * ends in a dispatch of its own, an indirect jump the CPU's branch
 * predictor learns per handler (what usually follows an ADDI, say),
 * where one switch's single jump mispredicts at most instructions.
 * Other compilers get the switch. */
#if defined(__GNUC__) && !defined(VM_NO_THREADED_DISPATCH)
#  define VM_THREADED 1
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wpedantic"     /* &&label and goto *: GNU C */
#else
#  define VM_THREADED 0
#endif

/* Decodes the instruction at p into d; its size. */
#if defined(__GNUC__)
__attribute__((always_inline))
#endif
static inline uint32_t decode_at(Decoded *d, const uint8_t *code, uint32_t p) {
    uint16_t h;
    memcpy(&h, code + p, 2);
    uint32_t raw = h, size = 2;
    if ((h & 0x3u) == 0x3u) {
        memcpy(&h, code + p + 2, 2);
        raw |= (uint32_t)h << 16;
        size = 4;
    }
    decode(d, raw, size);
    return size;
}

#if VM_JIT
/* The block at pc, or NULL if there's none (it doesn't build one). */
static const Block *vmblk_find(const uint8_t *code, uint32_t pc) {
    for (const Block *bk = VMBLK_HOME(pc); bk->code; ) {
        if (bk->pc == pc && bk->code == code) return bk;
        if (++bk == g_vmblk_index + VMBLK_IDX) bk = g_vmblk_index;
    }
    return NULL;
}
/* How often it ran, up to VMBLK_HOT. */
static uint32_t vmblk_runs(const uint8_t *code, uint32_t pc) {
    const Block *bk = vmblk_find(code, pc);
    return bk ? bk->runs : 0;
}

/* What to translate for the block at pc0: it, and on past its end along
 * the way it usually goes, so a run of short blocks is one. On past a
 * branch ahead, to the side that ran more so far; past a jump or a call,
 * at its target; past the return from that call. It ends where the way
 * isn't known (another JALR), at a branch back (a loop, if that's to
 * pc0), at code it has already, at an instruction the interpreter runs, at
 * VM_JIT_MAX, or, once it's VMBLK_JOIN long, at a translated block (the
 * same code again would only fill the buffer). An operation that isn't
 * translated but doesn't end a block (a division) keeps that block, and
 * so the rest, out of it. */
static Decoded  g_path_ops[VM_JIT_MAX];
static uint32_t g_path_pcs[VM_JIT_MAX];
static uint32_t vmblk_path(const uint8_t *code, uint32_t fetch_max, uint32_t pc0) {
    uint32_t n = 0, whole = 0, p = pc0;  /* whole: up to the last branch or jump it went past */
    uint32_t ret_reg = 0, ret_pc = 0;    /* the register that holds the last call's return address, or 0 */
    while (n < VM_JIT_MAX) {
        if ((p & 0xC0000001u) || p > fetch_max || p - pc0 + 0xFFFEu > 0x1FFFCu) break;
        uint32_t k = 0;
        while (k < n && g_path_pcs[k] != p) k++;
        if (k < n) break;                /* been here */
        if (n == whole && n >= VMBLK_JOIN) {
            const Block *bk = vmblk_find(code, p);
            if (bk && bk->native) break;
        }
        Decoded *const d = &g_path_ops[n];
        const uint32_t next = p + decode_at(d, code, p);
        g_path_pcs[n++] = p;
        if (d->op == DOP_SLOW) break;
        if (!vm_jit_translatable(d)) return whole;
        if (d->op >= DOP_BEQ && d->op <= DOP_BGEU) {
            const uint32_t to = p + (uint32_t)d->imm;
            if (to <= p) break;
            p = vmblk_runs(code, to) > vmblk_runs(code, next) ? to : next;
            whole = n;
        } else if (d->op == DOP_JAL) {
            p += (uint32_t)d->imm;
            if (d->rd != 32) { ret_reg = d->rd; ret_pc = next; }
            if (p == pc0) break;
            whole = n;
        } else if (d->op == DOP_JALR) {
            if (!ret_reg || d->rs1 != ret_reg || d->imm != 0) break;
            p = ret_pc;
            if (d->rd != 32) { ret_reg = d->rd; ret_pc = next; }
            whole = n;
        } else {
            if (ret_reg && vm_jit_writes(d) == ret_reg) ret_reg = 0;
            p = next;
        }
    }
    return n;
}

/* Translates bk, now that it's hot. When the current chunk of the code
 * buffer is too full for it, the oldest chunk's translations go (the
 * blocks stay, and are translated again if they heat up again), and the
 * code goes there: what's hot now is soon in the newer chunks. */
#  if defined(__GNUC__)
__attribute__((noinline))
#  endif
static void vmblk_translate(Block *bk, uint32_t fetch_max) {
    int full;
    const uint32_t n = vmblk_path(bk->code, fetch_max, bk->pc);
    bk->native_n = (uint8_t)n;
    bk->native = vm_jit_translate(g_path_ops, g_path_pcs, n, &full);
    if (!bk->native && full) {
        uintptr_t lo, hi;
        vm_jit_next_chunk(&lo, &hi);
        for (uint32_t i = 0; i < VMBLK_IDX; i++) {
            Block *b = &g_vmblk_index[i];
            if ((uintptr_t)b->native >= lo && (uintptr_t)b->native < hi) { b->native = NULL; b->runs = 0; }
        }
        bk->native = vm_jit_translate(g_path_ops, g_path_pcs, n, &full);
    }
    bk->runs = VMBLK_HOT;                /* tried: not again until its code goes */
}
#endif

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void vmblk_flush(void) {
    memset(g_vmblk_index, 0, sizeof g_vmblk_index);
    g_vmblk_used = g_vmblk_blocks = 0;
#if VM_JIT
    vm_jit_reset();                      /* the translations went with the blocks */
#endif
}

/* Decodes the block at pc into bk, the empty index entry its search
 * ended at, and returns it. pc is fetchable (in the code region, with
 * room for a whole instruction: the caller checked), and lo is its first
 * halfword. When the operations' pool or the index is too full for
 * another block, it starts over. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static Block *vmblk_build(Block *bk, const uint8_t *code, uint32_t fetch_max,
                          uint32_t pc, uint16_t lo) {
    if (g_vmblk_used > VMBLK_OPS - (VMBLK_MAX + 1u) || g_vmblk_blocks >= VMBLK_FULL) {
        vmblk_flush();
        bk = VMBLK_HOME(pc);
    }
    Decoded *const ops = &g_vmblk_ops[g_vmblk_used];
    uint32_t n = 0, p = pc;
    do {
        Decoded *d = &ops[n++];
        p += decode_at(d, code, p);
        if (d->op == DOP_SLOW || (d->op >= DOP_BEQ && d->op <= DOP_JALR)) break;
    } while (n < VMBLK_MAX && !(p & 0xC0000001u) && p <= fetch_max);
    memset(&ops[n], 0, sizeof ops[n]);
    ops[n].op = DOP_END;
    bk->code  = code;
    bk->pc    = pc;
    bk->lo    = lo;
    bk->start = (uint16_t)g_vmblk_used;
    bk->n     = (uint8_t)n;
#if VM_JIT
    bk->runs   = 0;
    bk->native = NULL;
#endif
    g_vmblk_used += n + 1u;
    g_vmblk_blocks++;
    return bk;
}

static bool run_cached(VmCpu *cpu, uint32_t budget, uint32_t *out_steps, bool exact) {
    uint32_t *const x = cpu->regs;
    const uint8_t *const code = cpu->regions[VM_REGION_CODE].base;
    const uint32_t code_len   = cpu->regions[VM_REGION_CODE].length;
    const bool     fetch_ok   = code && code_len >= 4;
    const uint32_t fetch_max  = fetch_ok ? code_len - 4 : 0;
    const uint64_t retired0   = cpu->instructions_retired;
    /* The regions the loads and stores reach most, as of this call (only
     * the host changes them, between calls): base, length, and the
     * length a store may reach (0 if read-only). SHARED's entry is
     * empty, so its accesses (and its L2 half's) take the general path. */
    const uint8_t *rbase[4];
    uint32_t rlen[4], wlen[4];
    for (unsigned i = 0; i < 3; i++) {
        rbase[i] = cpu->regions[i].base;
        rlen[i]  = cpu->regions[i].base ? cpu->regions[i].length : 0;
        wlen[i]  = cpu->regions[i].writable ? rlen[i] : 0;
    }
    rbase[3] = NULL;
    rlen[3]  = wlen[3] = 0;
#if VM_JIT
    VmJitCtx jc;                         /* the same, for the translated blocks, and their count */
    for (unsigned i = 0; i < 4; i++) jc.r[i] = (VmJitRegion){ rbase[i], rlen[i], wlen[i], wlen[i] >= 8u ? wlen[i] - 8u : 0u };
    jc.flops   = 0;
    {                                    /* the indirect jumps' table is one VM's code's at a time */
        static const uint8_t *table_code;
        if (table_code != code) { vm_jit_targets_clear(); table_code = code; }
    }
    uint32_t link = 0, link_epoch = 0;   /* an exit to link to the block at pc, once it's found */
    bool     jump = false;               /* an indirect jump to put in the table, once pc's block is found */
    /* FPSCR.DN while it runs: a translated block's NaN results are then
     * RISC-V's canonical NaN, as the interpreter makes its own anyway. */
    uint32_t fpscr0;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr0));
    __asm__ volatile("vmsr fpscr, %0" : : "r"(fpscr0 | (1u << 25)));
#endif
    uint32_t pc = cpu->pc, steps = 0;   /* steps: retired before this block */
    uint32_t insn, size, rd, imm, a, b;
    const Decoded *d = NULL, *b0 = NULL; /* the operation, and its block's first */
    bool expired = true;

    if (g_vmblk_gen != g_code_gen) {
        vmblk_flush();
        g_vmblk_gen = g_code_gen;
    }

#define SYNC()  (cpu->pc = pc)
#define TRAP()  do { expired = false; goto out; } while (0)
    /* A trap at the operation d: those before it in the block retired. */
#define FAULT() do { steps += (uint32_t)(d - b0); cpu->trap_count++; TRAP(); } while (0)
#define LOAD_OP()                                                           \
    do {                                                                    \
        rd = d->rd; imm = (uint32_t)d->imm; size = d->len;                  \
        a = x[d->rs1]; b = x[d->rs2];                                       \
    } while (0)

#if VM_THREADED
    static const void *const k_label[] = {
        [DOP_SLOW] = &&L_SLOW,
        [DOP_ADDI] = &&L_ADDI, [DOP_SLTI] = &&L_SLTI, [DOP_SLTIU] = &&L_SLTIU,
        [DOP_XORI] = &&L_XORI, [DOP_ORI] = &&L_ORI, [DOP_ANDI] = &&L_ANDI,
        [DOP_SLLI] = &&L_SLLI, [DOP_SRLI] = &&L_SRLI, [DOP_SRAI] = &&L_SRAI,
        [DOP_ADD] = &&L_ADD, [DOP_SUB] = &&L_SUB, [DOP_SLL] = &&L_SLL,
        [DOP_SLT] = &&L_SLT, [DOP_SLTU] = &&L_SLTU, [DOP_XOR] = &&L_XOR,
        [DOP_SRL] = &&L_SRL, [DOP_SRA] = &&L_SRA, [DOP_OR] = &&L_OR, [DOP_AND] = &&L_AND,
        [DOP_MUL] = &&L_MUL, [DOP_MULH] = &&L_MULH, [DOP_MULHSU] = &&L_MULHSU,
        [DOP_MULHU] = &&L_MULHU, [DOP_DIV] = &&L_DIV, [DOP_DIVU] = &&L_DIVU,
        [DOP_REM] = &&L_REM, [DOP_REMU] = &&L_REMU,
        [DOP_LUI] = &&L_LUI, [DOP_AUIPC] = &&L_AUIPC,
        [DOP_LB] = &&L_LB, [DOP_LH] = &&L_LH, [DOP_LW] = &&L_LW,
        [DOP_LBU] = &&L_LBU, [DOP_LHU] = &&L_LHU,
        [DOP_SB] = &&L_SB, [DOP_SH] = &&L_SH, [DOP_SW] = &&L_SW,
        [DOP_BEQ] = &&L_BEQ, [DOP_BNE] = &&L_BNE, [DOP_BLT] = &&L_BLT,
        [DOP_BGE] = &&L_BGE, [DOP_BLTU] = &&L_BLTU, [DOP_BGEU] = &&L_BGEU,
        [DOP_JAL] = &&L_JAL, [DOP_JALR] = &&L_JALR, [DOP_END] = &&L_END,
#if VM_FPU_FAST_PATH
        [DOP_FLW ... DOP_FMV_W_X] = &&L_SLOW,        /* the slow path's handler sends them to fp_dop */
#endif
    };
#  define DISPATCH()    goto *k_label[d->op]
#  define CASE(op)      L_##op:
#  define DEFAULT_CASE
#else
#  define DISPATCH()    goto dispatch
#  define CASE(op)      case DOP_##op:
#  define DEFAULT_CASE  default:
#endif
    /* On to the block's next operation, pc past this one's instruction. */
#define NEXT()    do { pc += size; d++; LOAD_OP(); DISPATCH(); } while (0)
    /* A block's last instruction retired, pc already set: the next block. */
#define NEXT_AT() do { steps += (uint32_t)(d - b0) + 1u; goto lookup; } while (0)

lookup:
    if (steps >= budget) goto out;
    if (!fetch_ok || (pc & 0xC0000001u) || pc > fetch_max) {
#if VM_JIT
        link = 0;
        jump = false;
#endif
        goto single;
    }
    {
        uint16_t lo;
        memcpy(&lo, code + pc, 2);
        Block *bk = VMBLK_HOME(pc);
        while (bk->pc != pc || bk->code != code || bk->lo != lo) {
            if (!bk->code) { bk = vmblk_build(bk, code, fetch_max, pc, lo); break; }
            if (++bk == g_vmblk_index + VMBLK_IDX) bk = g_vmblk_index;
        }
#if VM_JIT
        if (link) {                      /* the exit that came here goes straight here next time */
            if (bk->native && link_epoch == vm_jit_epoch()) vm_jit_link(link, bk->native);
            link = 0;
        }
        if (jump) {                      /* and the indirect jump that did, through the table */
            if (bk->native) vm_jit_target(pc, bk->native);
            jump = false;
        }
#endif
        /* The budget's end comes inside it: one instruction at a time
         * to the end (vm_step's exact count), or, for a scheduler's slice
         * (vm_step_slice), stop here, at the block's start, a few short.
         * Stepping into it would start the next slice partway in, at a PC
         * that's no block's start: a new block from there for each slice,
         * filling the cache, whose flush takes every translation with it.
         * A slice shorter than its first block steps. A translation may
         * go on past the block's end: a slice that's too short for it ends
         * here too, or else the block itself is interpreted. */
        uint32_t need = bk->n;
#if VM_JIT
        if (!exact && steps && bk->native && bk->native_n > need) need = bk->native_n;
#endif
        if (budget - steps < need) {
            if (!exact && steps) goto out;
            goto single;
        }
        b0 = d = &g_vmblk_ops[bk->start];
#if VM_JIT
        if (!bk->native && bk->runs < VMBLK_HOT && ++bk->runs == VMBLK_HOT && vm_jit_enabled())
            vmblk_translate(bk, fetch_max);
        if (bk->native && budget - steps >= bk->native_n) {   /* translated: it, and the blocks it chains to */
            jc.left = (int32_t)(budget - steps);
            uint64_t r = vm_jit_run(bk->native, x, &jc);
            uint32_t what = (uint32_t)(r >> 32);
            pc = (uint32_t)r;
            steps = budget - (uint32_t)jc.left;
            cpu->flops_retired += jc.flops;
            jc.flops = 0;
            if (what == VM_JIT_STEP) goto single;
            if (what == VM_JIT_JUMP) jump = true;
            else if (what >= 0x100u) { link = what; link_epoch = vm_jit_epoch(); }
            goto lookup;
        }
#endif
    }
    LOAD_OP();
    DISPATCH();

    /* One instruction through execute_one: code outside the code
     * region (or in its last two bytes), a fetch fault, or a budget too
     * short for the block. */
single:
    SYNC();
    if (!fetch_instruction(cpu, &insn, &size)) { cpu->trap_count++; TRAP(); }
    cpu->instructions_retired = retired0 + steps;    /* the CSRs read them */
    {
        bool ok = execute_one(cpu, insn, size);
        pc = cpu->pc;
        x[0] = 0;
        if (!ok) {
            if (cpu->trap_cause != TRAP_ECALL) cpu->trap_count++;
            TRAP();
        }
    }
    steps++;
    goto lookup;

#if !VM_THREADED
dispatch:
    switch (d->op >= DOP_FLW ? (int)DOP_SLOW : (int)d->op) {
#endif

    CASE(ADDI)  x[rd] = a + imm;                        NEXT();
    CASE(SLTI)  x[rd] = (int32_t)a < (int32_t)imm;      NEXT();
    CASE(SLTIU) x[rd] = a < imm;                        NEXT();
    CASE(XORI)  x[rd] = a ^ imm;                        NEXT();
    CASE(ORI)   x[rd] = a | imm;                        NEXT();
    CASE(ANDI)  x[rd] = a & imm;                        NEXT();
    CASE(SLLI)  x[rd] = a << imm;                       NEXT();
    CASE(SRLI)  x[rd] = a >> imm;                       NEXT();
    CASE(SRAI)  x[rd] = sra32(a, imm);                  NEXT();
    CASE(ADD)   x[rd] = a + b;                          NEXT();
    CASE(SUB)   x[rd] = a - b;                          NEXT();
    CASE(SLL)   x[rd] = a << (b & 0x1Fu);               NEXT();
    CASE(SLT)   x[rd] = (int32_t)a < (int32_t)b;        NEXT();
    CASE(SLTU)  x[rd] = a < b;                          NEXT();
    CASE(XOR)   x[rd] = a ^ b;                          NEXT();
    CASE(SRL)   x[rd] = a >> (b & 0x1Fu);               NEXT();
    CASE(SRA)   x[rd] = sra32(a, b & 0x1Fu);            NEXT();
    CASE(OR)    x[rd] = a | b;                          NEXT();
    CASE(AND)   x[rd] = a & b;                          NEXT();
    CASE(MUL)   x[rd] = a * b;                          NEXT();
    CASE(MULH)  x[rd] = (uint32_t)((uint64_t)((int64_t)(int32_t)a * (int64_t)(int32_t)b) >> 32); NEXT();
    CASE(MULHSU)x[rd] = (uint32_t)((uint64_t)((int64_t)(int32_t)a * (int64_t)(uint32_t)b) >> 32); NEXT();
    CASE(MULHU) x[rd] = (uint32_t)(((uint64_t)a * (uint64_t)b) >> 32); NEXT();
    CASE(DIV)
        x[rd] = b == 0 ? 0xFFFFFFFFu
              : (a == 0x80000000u && b == 0xFFFFFFFFu) ? 0x80000000u
              : (uint32_t)((int32_t)a / (int32_t)b);
        NEXT();
    CASE(DIVU)  x[rd] = b == 0 ? 0xFFFFFFFFu : a / b;   NEXT();
    CASE(REM)
        x[rd] = b == 0 ? a
              : (a == 0x80000000u && b == 0xFFFFFFFFu) ? 0u
              : (uint32_t)((int32_t)a % (int32_t)b);
        NEXT();
    CASE(REMU)  x[rd] = b == 0 ? a : a % b;             NEXT();
    CASE(LUI)   x[rd] = imm;                            NEXT();
    CASE(AUIPC) x[rd] = pc + imm;                       NEXT();

    /* Loads and stores: the region's base and length from the snapshot
     * (rbase, rlen, wlen), one compare for the bounds and alignment
     * both; anything else (a fault, SHARED, its L2 half) takes the
     * general path, xlat_read or xlat_write, which records the trap. */
#define FAST_OK(addr, n, lim)                                               \
    (!((addr) & ((n) - 1u)) && ((addr) & 0x3FFFFFFFu) + (n) <= lim[(addr) >> 30])
#define FAST_P(addr) (rbase[(addr) >> 30] + ((addr) & 0x3FFFFFFFu))
    CASE(LB) {
        uint32_t addr = a + imm;
        if (FAST_OK(addr, 1u, rlen)) { x[rd] = (uint32_t)(int32_t)(int8_t)*FAST_P(addr); NEXT(); }
        SYNC();
        const uint8_t *p = xlat_read(cpu, addr, 1, TRAP_LOAD_FAULT);
        if (!p) FAULT();
        x[rd] = (uint32_t)(int32_t)(int8_t)*p;
        NEXT();
    }
    CASE(LBU) {
        uint32_t addr = a + imm;
        if (FAST_OK(addr, 1u, rlen)) { x[rd] = *FAST_P(addr); NEXT(); }
        SYNC();
        const uint8_t *p = xlat_read(cpu, addr, 1, TRAP_LOAD_FAULT);
        if (!p) FAULT();
        x[rd] = *p;
        NEXT();
    }
    CASE(LH) {
        uint32_t addr = a + imm;
        int16_t v;
        if (FAST_OK(addr, 2u, rlen)) { memcpy(&v, FAST_P(addr), 2); x[rd] = (uint32_t)(int32_t)v; NEXT(); }
        SYNC();
        if (addr & 0x1u) { access_fault(cpu, addr, TRAP_LOAD_MISALIGNED); FAULT(); }
        const uint8_t *p = xlat_read(cpu, addr, 2, TRAP_LOAD_FAULT);
        if (!p) FAULT();
        memcpy(&v, p, 2);
        x[rd] = (uint32_t)(int32_t)v;
        NEXT();
    }
    CASE(LHU) {
        uint32_t addr = a + imm;
        uint16_t v;
        if (FAST_OK(addr, 2u, rlen)) { memcpy(&v, FAST_P(addr), 2); x[rd] = v; NEXT(); }
        SYNC();
        if (addr & 0x1u) { access_fault(cpu, addr, TRAP_LOAD_MISALIGNED); FAULT(); }
        const uint8_t *p = xlat_read(cpu, addr, 2, TRAP_LOAD_FAULT);
        if (!p) FAULT();
        memcpy(&v, p, 2);
        x[rd] = v;
        NEXT();
    }
    CASE(LW) {
        uint32_t addr = a + imm;
        uint32_t v;
        if (FAST_OK(addr, 4u, rlen)) { memcpy(&v, FAST_P(addr), 4); x[rd] = v; NEXT(); }
        SYNC();
        if (addr & 0x3u) { access_fault(cpu, addr, TRAP_LOAD_MISALIGNED); FAULT(); }
        const uint8_t *p = xlat_read(cpu, addr, 4, TRAP_LOAD_FAULT);
        if (!p) FAULT();
        memcpy(&v, p, 4);
        x[rd] = v;
        NEXT();
    }
    CASE(SB) {
        uint32_t addr = a + imm;
        if (FAST_OK(addr, 1u, wlen)) { *(uint8_t *)FAST_P(addr) = (uint8_t)b; NEXT(); }
        SYNC();
        uint8_t *p = xlat_write(cpu, addr, 1);
        if (!p) FAULT();
        *p = (uint8_t)b;
        NEXT();
    }
    CASE(SH) {
        uint32_t addr = a + imm;
        uint16_t v = (uint16_t)b;
        if (FAST_OK(addr, 2u, wlen)) { memcpy((uint8_t *)FAST_P(addr), &v, 2); NEXT(); }
        SYNC();
        if (addr & 0x1u) { access_fault(cpu, addr, TRAP_STORE_MISALIGNED); FAULT(); }
        uint8_t *p = xlat_write(cpu, addr, 2);
        if (!p) FAULT();
        memcpy(p, &v, 2);
        NEXT();
    }
    CASE(SW) {
        uint32_t addr = a + imm;
        if (FAST_OK(addr, 4u, wlen)) { memcpy((uint8_t *)FAST_P(addr), &b, 4); NEXT(); }
        SYNC();
        if (addr & 0x3u) { access_fault(cpu, addr, TRAP_STORE_MISALIGNED); FAULT(); }
        uint8_t *p = xlat_write(cpu, addr, 4);
        if (!p) FAULT();
        memcpy(p, &b, 4);
        NEXT();
    }
#undef FAST_OK
#undef FAST_P

    CASE(BEQ)  pc += (a == b)                   ? imm : size; NEXT_AT();
    CASE(BNE)  pc += (a != b)                   ? imm : size; NEXT_AT();
    CASE(BLT)  pc += ((int32_t)a <  (int32_t)b) ? imm : size; NEXT_AT();
    CASE(BGE)  pc += ((int32_t)a >= (int32_t)b) ? imm : size; NEXT_AT();
    CASE(BLTU) pc += (a <  b)                   ? imm : size; NEXT_AT();
    CASE(BGEU) pc += (a >= b)                   ? imm : size; NEXT_AT();
    CASE(JAL)
        x[rd] = pc + size;
        pc += imm;
        NEXT_AT();
    CASE(JALR)
        x[rd] = pc + size;
        pc = (a + imm) & ~1u;                  /* a: rs1, read before rd was written */
        NEXT_AT();


    CASE(END) steps += (uint32_t)(d - b0); goto lookup;     /* pc is already past the block */

    DEFAULT_CASE
    CASE(SLOW) {
        SYNC();
        cpu->instructions_retired = retired0 + steps + (uint32_t)(d - b0);   /* the CSRs read them */
        bool ok;
#if VM_FPU_FAST_PATH
        /* The F and D ops in the table come here too: their handlers in
         * this loop slowed the integer ones (fp_dop says why). They don't
         * end a block. */
        if (d->op >= DOP_FLW) {
            ok = fp_dop(cpu, d);
            x[0] = 0;                          /* an FCMP, FCVT.W or FMV.X.W to x0 */
            if (ok) { pc = cpu->pc; d++; LOAD_OP(); DISPATCH(); }
            goto slow_trap;
        }
#endif
        ok = execute_one(cpu, (uint32_t)d->imm, size);
        pc = cpu->pc;
        x[0] = 0;
        if (ok) NEXT_AT();
    slow_trap:
        steps += (uint32_t)(d - b0);
        if (cpu->trap_cause != TRAP_ECALL) cpu->trap_count++;
        TRAP();
    }

#if !VM_THREADED
    }
#endif

out:
#if VM_JIT
    {                                    /* DN as it was; the flags as they are */
        uint32_t f;
        __asm__ volatile("vmrs %0, fpscr" : "=r"(f));
        __asm__ volatile("vmsr fpscr, %0" : : "r"((f & ~(1u << 25)) | (fpscr0 & (1u << 25))));
    }
#endif
    if (expired) SYNC();
    cpu->instructions_retired = retired0 + steps;
    *out_steps = steps;
    return expired;
#undef SYNC
#undef TRAP
#undef FAULT
#undef LOAD_OP
#undef DISPATCH
#undef CASE
#undef DEFAULT_CASE
#undef NEXT
#undef NEXT_AT
}

#if VM_THREADED
#  pragma GCC diagnostic pop
#endif

#else /* VM_DECODE_CACHE_BITS == 0: execute_one for every instruction */

void vm_code_changed(void) {}             /* nothing kept */

/* The fetch's usual case: the PC in the code region, with room for a
 * whole instruction. Anything else (a fault, the region's last two
 * bytes, code elsewhere) takes fetch_instruction. */
static inline bool fetch_fast(VmCpu *cpu, uint32_t *out_insn, uint32_t *out_size) {
    const VmRegion *code = &cpu->regions[VM_REGION_CODE];
    uint32_t pc = cpu->pc;
    if (!(pc & 0xC0000001u) && code->length >= 4 && pc <= code->length - 4) {
        uint16_t lo;
        memcpy(&lo, code->base + pc, 2);
        if ((lo & 0x3u) == 0x3u) {
            uint16_t hi;
            memcpy(&hi, code->base + pc + 2, 2);
            *out_insn = ((uint32_t)hi << 16) | lo;
            *out_size = 4;
        } else {
            *out_insn = lo;
            *out_size = 2;
        }
        return true;
    }
    return fetch_instruction(cpu, out_insn, out_size);
}

/* ============================================================
 *  step_once — one iteration of the dispatch loop, factored out
 *
 *  Returns:
 *    true if the instruction was retired normally and we should
 *         continue iterating (PC advanced, regs updated)
 *    false if we need to exit the loop (trap of any kind set in
 *         cpu->trap_cause; caller routes by inspecting it)
 *
 *  Marked static inline so the dispatch loop is one compilation
 *  unit and the compiler can fold the fetch+execute pair into the
 *  caller. This also makes future unrolling a small local change:
 *  the unrolled loop is just `step_once(cpu)` repeated N times
 *  with break-on-false checks between each.
 * ============================================================ */

static inline bool step_once(VmCpu *cpu) {
    uint32_t insn = 0;
    uint32_t insn_size = 0;

    if (!fetch_fast(cpu, &insn, &insn_size)) {
        cpu->trap_count++;
        return false;
    }

    if (!execute_one(cpu, insn, insn_size)) {
        /* ECALL is a routine exit, not an error — don't bump
         * trap_count for it. The dispatcher (vm_step) bumps
         * ecall_count separately when routing it. */
        if (cpu->trap_cause != TRAP_ECALL) {
            cpu->trap_count++;
        }
        return false;
    }

    /* x0 is hardwired to zero. Squash any write to regs[0]. */
    cpu->regs[0] = 0;
    cpu->instructions_retired++;
    return true;
}

#endif /* VM_DECODE_CACHE_BITS */

/* ============================================================
 *  vm_step — main dispatch loop
 * ============================================================ */

static VmStepResult step(VmCpu *cpu, uint32_t budget, uint32_t *out_steps, bool exact) {
    uint32_t steps = 0;

    if (!cpu) {
        if (out_steps) *out_steps = 0;
        return VM_STEP_HALTED;
    }

    if (cpu->halted) {
        if (out_steps) *out_steps = 0;
        return VM_STEP_HALTED;
    }

    /* Clear trap state at the start of every step call. Any
     * trap that occurred on a previous call has been reported;
     * resuming means a clean slate. */
    cpu->trap_cause = TRAP_NONE;
    cpu->trap_pc    = 0;
    cpu->trap_addr  = 0;
    cpu->trap_insn  = 0;

    /* The host FPU's flags accrue to this VM's fcsr while it steps. */
    vm_fpu_host_clear();
#if VM_DECODE_CACHE_BITS > 0
    bool expired = run_cached(cpu, budget, &steps, exact);
#else
    (void)exact;
    bool expired = true;
    while (steps < budget) {
        if (!step_once(cpu)) { expired = false; break; }
        steps++;
    }
#endif
    cpu->fcsr |= vm_fpu_host_take();
    if (out_steps) *out_steps = steps;
    if (expired) return VM_STEP_QUANTUM_EXPIRED;

    switch (cpu->trap_cause) {
        case TRAP_ECALL:
            cpu->ecall_count++;
            return VM_STEP_ECALL;
        case TRAP_HALT:
            cpu->halted = true;
            return VM_STEP_HALTED;
        default:
            return VM_STEP_TRAPPED;
    }
}

VmStepResult vm_step(VmCpu *cpu, uint32_t budget, uint32_t *out_steps) {
    return step(cpu, budget, out_steps, true);
}
VmStepResult vm_step_slice(VmCpu *cpu, uint32_t budget, uint32_t *out_steps) {
    return step(cpu, budget, out_steps, false);
}
