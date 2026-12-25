/* Tests for the F and D extensions, instruction by instruction: each
 * hand-assembled, run through vm_step, its result and fflags checked
 * against what the RISC-V spec says. Edge cases are the point: NaN
 * boxing, the canonical NaN, signed zeros, fmin/fmax's NaN rules,
 * saturating conversions, the rounding modes (static and dynamic),
 * fused multiply-add's single rounding, the compressed forms, and the
 * floating-point CSRs.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#if defined(VM_FPU_SOFT_ONLY)
#  define HXTESTS_SUITE "vm_core_f_soft"     /* the linux-fpu-soft target: no host FPU, no decode cache */
#else
#  define HXTESTS_SUITE "vm_core_f"
#endif
#include "hxtests.h"
#include "vm/vm_core.h"

#include <stdint.h>
#include <string.h>

enum { NX = 1, UF = 2, OF = 4, DZ = 8, NV = 16 };
enum { RNE = 0, RTZ = 1, RDN = 2, RUP = 3, RMM = 4, DYN = 7 };
enum { OP_FP = 0x53, LOAD_FP = 0x07, STORE_FP = 0x27, SYSTEM = 0x73,
       FMADD = 0x43, FMSUB = 0x47, FNMSUB = 0x4B, FNMADD = 0x4F };

#define BOX(v) (0xFFFFFFFF00000000ull | (uint32_t)(v))
#define QNAN_S 0x7FC00000u
#define QNAN_D 0x7FF8000000000000ull

/* ---- Encoding --------------------------------------------------- */

static uint32_t R(uint32_t f7, uint32_t rs2, uint32_t rs1, uint32_t f3, uint32_t rd, uint32_t op) {
    return (f7 << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | op;
}
static uint32_t R4(uint32_t op, uint32_t fmt, uint32_t rs3, uint32_t rs2, uint32_t rs1, uint32_t rm, uint32_t rd) {
    return (rs3 << 27) | (fmt << 25) | (rs2 << 20) | (rs1 << 15) | (rm << 12) | (rd << 7) | op;
}
static uint32_t I(int32_t imm, uint32_t rs1, uint32_t f3, uint32_t rd, uint32_t op) {
    return (((uint32_t)imm & 0xFFFu) << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | op;
}
static uint32_t S(int32_t imm, uint32_t rs2, uint32_t rs1, uint32_t f3, uint32_t op) {
    uint32_t u = (uint32_t)imm & 0xFFFu;
    return ((u >> 5) << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | ((u & 0x1Fu) << 7) | op;
}
static uint32_t CSR(uint32_t csr, uint32_t rs1, uint32_t f3, uint32_t rd) {
    return (csr << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | SYSTEM;
}

/* ---- Fixture: code at 0, 64 bytes of data at 0x80000000 --------- */

typedef struct {
    uint8_t  code[256];
    uint8_t  data[64];
    uint32_t n, count;
    VmCpu    cpu;
} Fx;

static Fx g;

static void fx(void) {
    memset(&g, 0, sizeof g);
    vm_init(&g.cpu, 0);
    g.cpu.regions[VM_REGION_CODE].base = g.code;
    g.cpu.regions[VM_REGION_CODE].length = sizeof g.code;
    g.cpu.regions[2].base = g.data;
    g.cpu.regions[2].length = sizeof g.data;
    g.cpu.regions[2].writable = true;
}

static void emit(uint32_t insn) {
    memcpy(g.code + g.n, &insn, 4);
    g.n += 4;
    g.count++;
}

static void emit16(uint16_t insn) {
    memcpy(g.code + g.n, &insn, 2);
    g.n += 2;
    g.count++;
}

/* Runs what was emitted; true if all of it retired. */
static bool run(void) {
    uint32_t used = 0;
    VmStepResult r = vm_step(&g.cpu, g.count, &used);
    return r == VM_STEP_QUANTUM_EXPIRED && used == g.count;
}

/* One OP-FP instruction, f3 = f1 op f2 (rm in the funct3 field). */
static uint64_t op2(uint32_t f7, uint32_t rm, uint64_t a, uint64_t b) {
    fx();
    g.cpu.fregs[1] = a;
    g.cpu.fregs[2] = b;
    emit(R(f7, 2, 1, rm, 3, OP_FP));
    if (!run()) return 0xDEADDEADDEADDEADull;
    return g.cpu.fregs[3];
}

/* One single-operand OP-FP instruction (rs2 field 0), f3 = op f1. */
static uint64_t op1(uint32_t f7, uint32_t rm, uint64_t a) {
    fx();
    g.cpu.fregs[1] = a;
    emit(R(f7, 0, 1, rm, 3, OP_FP));
    if (!run()) return 0xDEADDEADDEADDEADull;
    return g.cpu.fregs[3];
}

/* One OP-FP instruction with an integer result, x3 = f1 op f2. */
static uint32_t op2x(uint32_t f7, uint32_t rs2, uint32_t f3, uint64_t a, uint64_t b) {
    fx();
    g.cpu.fregs[1] = a;
    g.cpu.fregs[2] = b;
    emit(R(f7, rs2, 1, f3, 3, OP_FP));
    if (!run()) return 0xDEADDEADu;
    return g.cpu.regs[3];
}

static uint64_t fma4(uint32_t op, uint32_t fmt, uint32_t rm, uint64_t a, uint64_t b, uint64_t c) {
    fx();
    g.cpu.fregs[1] = a;
    g.cpu.fregs[2] = b;
    g.cpu.fregs[4] = c;
    emit(R4(op, fmt, 4, 2, 1, rm, 3));
    if (!run()) return 0xDEADDEADDEADDEADull;
    return g.cpu.fregs[3];
}

#define FL() ((int)(g.cpu.fcsr & 0x1Fu))
#define EQ64(want, got) HXREQUIRE((uint64_t)(want) == (uint64_t)(got))

/* ============================================================
 *  Loads, stores, NaN boxing
 * ============================================================ */

HXTEST(flw_boxes_the_single) {
    fx();
    uint32_t one = 0x3F800000u;
    memcpy(g.data + 8, &one, 4);
    g.cpu.regs[5] = 0x80000000u;
    emit(I(8, 5, 2, 7, LOAD_FP));                 /* flw f7, 8(x5) */
    HXREQUIRE(run());
    EQ64(BOX(0x3F800000u), g.cpu.fregs[7]);
}

HXTEST(fld_fsd_round_trip) {
    fx();
    uint64_t pi = 0x400921FB54442D18ull;
    memcpy(g.data, &pi, 8);
    g.cpu.regs[5] = 0x80000000u;
    emit(I(0, 5, 3, 7, LOAD_FP));                 /* fld f7, 0(x5) */
    emit(S(16, 7, 5, 3, STORE_FP));               /* fsd f7, 16(x5) */
    HXREQUIRE(run());
    EQ64(pi, g.cpu.fregs[7]);
    uint64_t back;
    memcpy(&back, g.data + 16, 8);
    EQ64(pi, back);
}

HXTEST(fsw_stores_the_low_half_unboxed_or_not) {
    fx();
    g.cpu.fregs[7] = 0x1234567889ABCDEFull;       /* not a boxed single */
    g.cpu.regs[5] = 0x80000000u;
    emit(S(4, 7, 5, 2, STORE_FP));                /* fsw f7, 4(x5) */
    HXREQUIRE(run());
    uint32_t v;
    memcpy(&v, g.data + 4, 4);
    HXREQUIRE_EQ_INT((int)0x89ABCDEFu, (int)v);
}

HXTEST(fld_needs_only_word_alignment) {
    fx();
    g.cpu.regs[5] = 0x80000004u;
    emit(I(0, 5, 3, 7, LOAD_FP));                 /* fld f7, 0(x5): 4-aligned is fine */
    HXREQUIRE(run());
    fx();
    g.cpu.regs[5] = 0x80000002u;
    emit(I(0, 5, 3, 7, LOAD_FP));
    uint32_t used;
    HXREQUIRE_EQ_INT(VM_STEP_TRAPPED, vm_step(&g.cpu, 1, &used));
    HXREQUIRE_EQ_INT(TRAP_LOAD_MISALIGNED, g.cpu.trap_cause);
}

HXTEST(unboxed_single_operand_is_the_canonical_nan) {
    /* f1 holds 1.0f without the box: as a single it's NaN */
    EQ64(BOX(QNAN_S), op2(0x00, RNE, 0x000000003F800000ull, BOX(0x3F800000u)));
    HXREQUIRE_EQ_INT(0, FL());                    /* a quiet NaN: no NV */
}

/* ============================================================
 *  Arithmetic
 * ============================================================ */

HXTEST(fadd_s_exact_and_boxed) {
    EQ64(BOX(0x40400000u), op2(0x00, RNE, BOX(0x3F800000u), BOX(0x40000000u)));   /* 1+2 */
    HXREQUIRE_EQ_INT(0, FL());
}

HXTEST(fadd_s_inexact) {
    EQ64(BOX(0x3F800000u), op2(0x00, RNE, BOX(0x3F800000u), BOX(0x30800000u)));   /* 1 + 2^-30 */
    HXREQUIRE_EQ_INT(NX, FL());
}

HXTEST(fsub_d_and_signed_zero) {
    EQ64(0x0000000000000000ull, op2(0x05, RNE, 0x3FF0000000000000ull, 0x3FF0000000000000ull));
    EQ64(0x8000000000000000ull, op2(0x05, RDN, 0x3FF0000000000000ull, 0x3FF0000000000000ull));
}

HXTEST(fmul_d_overflow) {
    EQ64(0x7FF0000000000000ull, op2(0x09, RNE, 0x7FEFFFFFFFFFFFFFull, 0x4000000000000000ull));
    HXREQUIRE_EQ_INT(OF | NX, FL());
    EQ64(0x7FEFFFFFFFFFFFFFull, op2(0x09, RTZ, 0x7FEFFFFFFFFFFFFFull, 0x4000000000000000ull));
    HXREQUIRE_EQ_INT(OF | NX, FL());
}

HXTEST(fdiv_by_zero_and_zero_by_zero) {
    EQ64(BOX(0x7F800000u), op2(0x0C, RNE, BOX(0x3F800000u), BOX(0)));
    HXREQUIRE_EQ_INT(DZ, FL());
    EQ64(BOX(QNAN_S), op2(0x0C, RNE, BOX(0), BOX(0)));
    HXREQUIRE_EQ_INT(NV, FL());
    EQ64(0xFFF0000000000000ull, op2(0x0D, RNE, 0xBFF0000000000000ull, 0));
    HXREQUIRE_EQ_INT(DZ, FL());
}

HXTEST(nan_results_are_canonical) {
    /* a NaN with a payload in, the canonical NaN out */
    EQ64(QNAN_D, op2(0x01, RNE, 0xFFF8000000001234ull, 0x3FF0000000000000ull));
    HXREQUIRE_EQ_INT(0, FL());
    /* a signaling NaN: NV, and still canonical */
    EQ64(QNAN_D, op2(0x09, RNE, 0x7FF0000000000001ull, 0x3FF0000000000000ull));
    HXREQUIRE_EQ_INT(NV, FL());
    EQ64(BOX(QNAN_S), op2(0x04, RNE, BOX(0x7F800000u), BOX(0x7F800000u)));   /* inf - inf */
    HXREQUIRE_EQ_INT(NV, FL());
}

HXTEST(subnormals_are_kept) {
    /* min normal / 2: a subnormal, exact */
    EQ64(BOX(0x00400000u), op2(0x0C, RNE, BOX(0x00800000u), BOX(0x40000000u)));
    HXREQUIRE_EQ_INT(0, FL());
    /* min subnormal * 0.5: underflows to 0 (ties to even) */
    EQ64(BOX(0), op2(0x08, RNE, BOX(0x00000001u), BOX(0x3F000000u)));
    HXREQUIRE_EQ_INT(UF | NX, FL());
    /* a subnormal operand to an add */
    EQ64(0x0000000000000002ull, op2(0x01, RNE, 1, 1));
    HXREQUIRE_EQ_INT(0, FL());
}

HXTEST(fsqrt) {
    EQ64(0x3FF6A09E667F3BCDull, op1(0x2D, RNE, 0x4000000000000000ull));   /* sqrt(2) */
    HXREQUIRE_EQ_INT(NX, FL());
    EQ64(BOX(0x40400000u), op1(0x2C, RNE, BOX(0x41100000u)));              /* sqrt(9) = 3 */
    HXREQUIRE_EQ_INT(0, FL());
    EQ64(BOX(QNAN_S), op1(0x2C, RNE, BOX(0xBF800000u)));                  /* sqrt(-1) */
    HXREQUIRE_EQ_INT(NV, FL());
    EQ64(0x8000000000000000ull, op1(0x2D, RNE, 0x8000000000000000ull));   /* sqrt(-0) = -0 */
    HXREQUIRE_EQ_INT(0, FL());
    EQ64(0x3FF6A09E667F3BCCull, op1(0x2D, RTZ, 0x4000000000000000ull));   /* rounded down */
}

/* ============================================================
 *  Fused multiply-add
 * ============================================================ */

HXTEST(fmadd_rounds_once) {
    /* a = b = 1 + 2^-12, c = -(1 + 2^-11): a*b + c = 2^-24 exactly.
     * Rounding a*b first would give 1 + 2^-11 (a tie, to even), and 0. */
    EQ64(BOX(0x33800000u), fma4(FMADD, 0, RNE, BOX(0x3F800800u), BOX(0x3F800800u), BOX(0xBF801000u)));
    HXREQUIRE_EQ_INT(0, FL());
}

HXTEST(fmadd_family_signs) {
    uint64_t two = 0x4000000000000000ull, three = 0x4008000000000000ull, one = 0x3FF0000000000000ull;
    EQ64(0x401C000000000000ull, fma4(FMADD, 1, RNE, two, three, one));    /*  2*3+1 =  7 */
    EQ64(0x4014000000000000ull, fma4(FMSUB, 1, RNE, two, three, one));    /*  2*3-1 =  5 */
    EQ64(0xC014000000000000ull, fma4(FNMSUB, 1, RNE, two, three, one));   /* -2*3+1 = -5 */
    EQ64(0xC01C000000000000ull, fma4(FNMADD, 1, RNE, two, three, one));   /* -2*3-1 = -7 */
    /* FNMADD of zeros: -(+0 * +0) - (+0) = -0 */
    EQ64(0x8000000000000000ull, fma4(FNMADD, 1, RNE, 0, 0, 0));
}

HXTEST(fmadd_inf_times_zero_plus_qnan_is_invalid) {
    EQ64(QNAN_D, fma4(FMADD, 1, RNE, 0x7FF0000000000000ull, 0, QNAN_D));
    HXREQUIRE_EQ_INT(NV, FL());
    EQ64(BOX(QNAN_S), fma4(FMADD, 0, RNE, BOX(0), BOX(0xFF800000u), BOX(QNAN_S)));
    HXREQUIRE_EQ_INT(NV, FL());
    /* qNaN addend alone: quiet */
    EQ64(QNAN_D, fma4(FMADD, 1, RNE, 0x3FF0000000000000ull, 0x3FF0000000000000ull, QNAN_D));
    HXREQUIRE_EQ_INT(0, FL());
}

/* ============================================================
 *  Sign injection, min/max, compares, classify
 * ============================================================ */

HXTEST(fsgnj_variants) {
    uint64_t m3 = 0xC008000000000000ull, p1 = 0x3FF0000000000000ull;
    EQ64(0x4008000000000000ull, op2(0x11, 0, m3, p1));   /* fsgnj: sign of f2 */
    EQ64(0xC008000000000000ull, op2(0x11, 1, m3, p1));   /* fsgnjn: not f2's */
    EQ64(0xC008000000000000ull, op2(0x11, 2, m3, p1));   /* fsgnjx: xor */
    EQ64(0x4008000000000000ull, op2(0x11, 2, m3, m3));   /* fabs.d */
    EQ64(BOX(0xBF800000u), op2(0x10, 1, BOX(0x3F800000u), BOX(0x3F800000u)));   /* fneg.s */
    HXREQUIRE_EQ_INT(0, FL());
}

HXTEST(fmin_fmax_zeros_and_nans) {
    EQ64(BOX(0x80000000u), op2(0x14, 0, BOX(0x00000000u), BOX(0x80000000u)));   /* min(+0,-0) = -0 */
    EQ64(BOX(0x00000000u), op2(0x14, 1, BOX(0x80000000u), BOX(0x00000000u)));   /* max(-0,+0) = +0 */
    EQ64(BOX(0x3F800000u), op2(0x14, 0, BOX(QNAN_S), BOX(0x3F800000u)));        /* min(NaN,1) = 1 */
    HXREQUIRE_EQ_INT(0, FL());
    EQ64(BOX(QNAN_S), op2(0x14, 1, BOX(0x7FC01234u), BOX(0xFFC00000u)));        /* both NaN: canonical */
    EQ64(0x3FF0000000000000ull, op2(0x15, 1, 0x7FF0000000000001ull, 0x3FF0000000000000ull));   /* sNaN */
    HXREQUIRE_EQ_INT(NV, FL());
    EQ64(0xC000000000000000ull, op2(0x15, 0, 0xC000000000000000ull, 0x3FF0000000000000ull));
}

HXTEST(compares_and_nans) {
    uint64_t one = BOX(0x3F800000u), two = BOX(0x40000000u), qn = BOX(QNAN_S), sn = BOX(0x7F800001u);
    HXREQUIRE_EQ_INT(1, (int)op2x(0x50, 2, 1, one, two));   /* flt 1<2 */
    HXREQUIRE_EQ_INT(0, (int)op2x(0x50, 2, 1, two, one));
    HXREQUIRE_EQ_INT(1, (int)op2x(0x50, 2, 0, one, one));   /* fle */
    HXREQUIRE_EQ_INT(1, (int)op2x(0x50, 2, 2, one, one));   /* feq */
    HXREQUIRE_EQ_INT(0, FL());
    HXREQUIRE_EQ_INT(0, (int)op2x(0x50, 2, 2, qn, one));    /* feq with a qNaN: 0, quiet */
    HXREQUIRE_EQ_INT(0, FL());
    HXREQUIRE_EQ_INT(0, (int)op2x(0x50, 2, 1, qn, one));    /* flt with a qNaN: 0, NV */
    HXREQUIRE_EQ_INT(NV, FL());
    HXREQUIRE_EQ_INT(0, (int)op2x(0x50, 2, 2, sn, one));    /* feq with an sNaN: NV */
    HXREQUIRE_EQ_INT(NV, FL());
    /* -0 and +0 are equal */
    HXREQUIRE_EQ_INT(1, (int)op2x(0x51, 2, 2, 0x8000000000000000ull, 0));
    HXREQUIRE_EQ_INT(0, (int)op2x(0x51, 2, 1, 0x8000000000000000ull, 0));
    HXREQUIRE_EQ_INT(1, (int)op2x(0x51, 2, 0, 0x8000000000000000ull, 0));
}

HXTEST(fclass_every_class) {
    static const struct { uint32_t v; int bit; } k[] = {
        { 0xFF800000u, 0 }, { 0xBF800000u, 1 }, { 0x807FFFFFu, 2 }, { 0x80000000u, 3 },
        { 0x00000000u, 4 }, { 0x00000001u, 5 }, { 0x3F800000u, 6 }, { 0x7F800000u, 7 },
        { 0x7F800001u, 8 }, { 0x7FC00000u, 9 },
    };
    for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++)
        HXREQUIRE_EQ_INT(1 << k[i].bit, (int)op2x(0x70, 0, 1, BOX(k[i].v), 0));
    HXREQUIRE_EQ_INT(1 << 9, (int)op2x(0x70, 0, 1, 0x3F800000ull, 0));   /* unboxed: the canonical NaN */
    HXREQUIRE_EQ_INT(1 << 5, (int)op2x(0x71, 0, 1, 0x0000000000000001ull, 0));
    HXREQUIRE_EQ_INT(1 << 2, (int)op2x(0x71, 0, 1, 0x8000000000000001ull, 0));
    HXREQUIRE_EQ_INT(1 << 8, (int)op2x(0x71, 0, 1, 0x7FF0000000000001ull, 0));
}

HXTEST(fmv_x_w_and_fmv_w_x) {
    HXREQUIRE_EQ_INT((int)0x89ABCDEFu, (int)op2x(0x70, 0, 0, 0x0123456789ABCDEFull, 0));   /* raw low half */
    fx();
    g.cpu.regs[5] = 0x40490FDBu;
    emit(R(0x78, 0, 5, 0, 7, OP_FP));             /* fmv.w.x f7, x5 */
    HXREQUIRE(run());
    EQ64(BOX(0x40490FDBu), g.cpu.fregs[7]);
}

/* ============================================================
 *  Conversions
 * ============================================================ */

static uint32_t cvt_w(uint32_t f7, uint32_t uns, uint32_t rm, uint64_t a) { return op2x(f7, uns, rm, a, 0); }

HXTEST(fcvt_w_s_rounding) {
    HXREQUIRE_EQ_INT(2, (int)cvt_w(0x60, 0, RNE, BOX(0x40200000u)));    /* 2.5 -> 2 */
    HXREQUIRE_EQ_INT(NX, FL());
    HXREQUIRE_EQ_INT(3, (int)cvt_w(0x60, 0, RMM, BOX(0x40200000u)));    /* 2.5 -> 3 */
    HXREQUIRE_EQ_INT(-3, (int)cvt_w(0x60, 0, RDN, BOX(0xC0200000u)));   /* -2.5 -> -3 */
    HXREQUIRE_EQ_INT(2, (int)cvt_w(0x60, 0, RTZ, BOX(0x402CCCCDu)));    /* 2.7 -> 2 */
    HXREQUIRE_EQ_INT(NX, FL());
    HXREQUIRE_EQ_INT(-3, (int)cvt_w(0x61, 0, RTZ, 0xC008000000000000ull)); /* -3.0: exact */
    HXREQUIRE_EQ_INT(0, FL());
    HXREQUIRE_EQ_INT(3, (int)cvt_w(0x60, 0, RUP, BOX(0x40066666u)));    /* 2.1 -> 3 */
}

HXTEST(fcvt_w_saturates) {
    HXREQUIRE_EQ_INT(0x7FFFFFFF, (int)cvt_w(0x60, 0, RTZ, BOX(QNAN_S)));
    HXREQUIRE_EQ_INT(NV, FL());
    HXREQUIRE_EQ_INT(0x7FFFFFFF, (int)cvt_w(0x60, 0, RTZ, BOX(0x7F800000u)));
    HXREQUIRE_EQ_INT((int)0x80000000u, (int)cvt_w(0x60, 0, RTZ, BOX(0xFF800000u)));
    HXREQUIRE_EQ_INT(0x7FFFFFFF, (int)cvt_w(0x60, 0, RTZ, BOX(0x4F32D05Eu)));   /* 3e9 */
    HXREQUIRE_EQ_INT(NV, FL());
    HXREQUIRE_EQ_INT((int)0x80000000u, (int)cvt_w(0x60, 0, RTZ, BOX(0xCF000000u)));   /* -2^31: exact */
    HXREQUIRE_EQ_INT(0, FL());
    HXREQUIRE_EQ_INT(0x7FFFFFFF, (int)cvt_w(0x61, 0, RTZ, 0x4202A05F20000000ull));   /* 1e10 */
    HXREQUIRE_EQ_INT(NV, FL());
    HXREQUIRE_EQ_INT(0x7FFFFFFF, (int)cvt_w(0x61, 0, RTZ, 0x41DFFFFFFFC00000ull));   /* 2^31 - 1: exact */
    HXREQUIRE_EQ_INT(0, FL());
}

HXTEST(fcvt_wu) {
    HXREQUIRE_EQ_INT(0, (int)cvt_w(0x60, 1, RTZ, BOX(0xBF800000u)));    /* -1 -> 0, NV */
    HXREQUIRE_EQ_INT(NV, FL());
    HXREQUIRE_EQ_INT(0, (int)cvt_w(0x60, 1, RTZ, BOX(0xBE99999Au)));    /* -0.3 -> 0, only NX */
    HXREQUIRE_EQ_INT(NX, FL());
    HXREQUIRE_EQ_INT(-1, (int)cvt_w(0x60, 1, RTZ, BOX(QNAN_S)));        /* NaN -> 2^32-1 */
    HXREQUIRE_EQ_INT(NV, FL());
    HXREQUIRE_EQ_INT((int)0xFFFFFF00u, (int)cvt_w(0x60, 1, RTZ, BOX(0x4F7FFFFFu)));
    HXREQUIRE_EQ_INT(0, FL());
}

HXTEST(fcvt_from_integers) {
    fx();
    g.cpu.regs[5] = 16777217;                      /* 2^24 + 1: a tie for a float */
    emit(R(0x68, 0, 5, RNE, 1, OP_FP));            /* fcvt.s.w f1, x5 */
    emit(R(0x68, 0, 5, RUP, 2, OP_FP));
    emit(R(0x69, 0, 5, RNE, 3, OP_FP));            /* fcvt.d.w f3, x5: exact */
    g.cpu.regs[6] = 0xFFFFFFFFu;
    emit(R(0x68, 1, 6, RNE, 4, OP_FP));            /* fcvt.s.wu f4, x6 */
    emit(R(0x69, 0, 6, RNE, 8, OP_FP));            /* fcvt.d.w f8, x6 = -1 */
    HXREQUIRE(run());
    EQ64(BOX(0x4B800000u), g.cpu.fregs[1]);
    EQ64(BOX(0x4B800001u), g.cpu.fregs[2]);
    EQ64(0x4170000010000000ull, g.cpu.fregs[3]);
    EQ64(BOX(0x4F800000u), g.cpu.fregs[4]);
    EQ64(0xBFF0000000000000ull, g.cpu.fregs[8]);
    HXREQUIRE_EQ_INT(NX, FL());
}

HXTEST(fcvt_between_precisions) {
    fx();
    g.cpu.fregs[1] = 0x4834C4D07D1A4BF6ull;        /* 1e40: over FLT_MAX */
    g.cpu.fregs[6] = 0x36A0000000000000ull;        /* 2^-149: the min subnormal float, exact */
    emit(R(0x20, 1, 1, RNE, 2, OP_FP));            /* fcvt.s.d f2, f1 */
    emit(R(0x20, 1, 1, RTZ, 3, OP_FP));
    HXREQUIRE(run());
    EQ64(BOX(0x7F800000u), g.cpu.fregs[2]);
    EQ64(BOX(0x7F7FFFFFu), g.cpu.fregs[3]);
    HXREQUIRE_EQ_INT(OF | NX, FL());
    fx();
    g.cpu.fregs[6] = 0x36A0000000000000ull;
    emit(R(0x20, 1, 6, RNE, 7, OP_FP));
    HXREQUIRE(run());
    EQ64(BOX(0x00000001u), g.cpu.fregs[7]);
    HXREQUIRE_EQ_INT(0, FL());
}

HXTEST(fcvt_d_s_quiets_a_signaling_nan) {
    fx();
    g.cpu.fregs[1] = BOX(0x7F800001u);
    g.cpu.fregs[2] = BOX(0x00000001u);             /* min subnormal float -> a normal double */
    emit(R(0x21, 0, 1, RNE, 3, OP_FP));            /* fcvt.d.s */
    emit(R(0x21, 0, 2, RNE, 4, OP_FP));
    HXREQUIRE(run());
    EQ64(QNAN_D, g.cpu.fregs[3]);
    EQ64(0x36A0000000000000ull, g.cpu.fregs[4]);
    HXREQUIRE_EQ_INT(NV, FL());
}

HXTEST(fcvt_s_d_underflow) {
    fx();
    g.cpu.fregs[1] = 0x3594000000000000ull;        /* ~2^-166: far under the subnormals */
    emit(R(0x20, 1, 1, RNE, 2, OP_FP));
    emit(R(0x20, 1, 1, RUP, 3, OP_FP));
    HXREQUIRE(run());
    EQ64(BOX(0), g.cpu.fregs[2]);
    EQ64(BOX(1), g.cpu.fregs[3]);                  /* rounded up: the min subnormal */
    HXREQUIRE_EQ_INT(UF | NX, FL());
}

/* ============================================================
 *  Rounding modes: static, dynamic (frm), and illegal ones
 * ============================================================ */

HXTEST(dynamic_rounding_uses_frm) {
    fx();
    g.cpu.fregs[1] = BOX(0x3F800000u);             /* 1 */
    g.cpu.fregs[2] = BOX(0x33C00000u);             /* 1.5 * 2^-24: over half an ulp of 1 */
    emit(CSR(0x002, RTZ, 5, 0));                   /* csrrwi x0, frm, 1 */
    emit(R(0x00, 2, 1, DYN, 3, OP_FP));            /* fadd.s f3, f1, f2, dyn */
    emit(R(0x00, 2, 1, RNE, 4, OP_FP));            /* static RNE: frm doesn't apply */
    HXREQUIRE(run());
    EQ64(BOX(0x3F800000u), g.cpu.fregs[3]);        /* truncated */
    EQ64(BOX(0x3F800001u), g.cpu.fregs[4]);
}

HXTEST(invalid_rounding_mode_is_illegal) {
    fx();
    emit(R(0x01, 2, 1, 5, 3, OP_FP));              /* rm 5: reserved */
    uint32_t used;
    HXREQUIRE_EQ_INT(VM_STEP_TRAPPED, vm_step(&g.cpu, 1, &used));
    HXREQUIRE_EQ_INT(TRAP_ILLEGAL_INSTR, g.cpu.trap_cause);
    fx();
    g.cpu.fcsr = 6u << 5;                          /* frm 6: invalid, so dyn is */
    emit(R(0x01, 2, 1, DYN, 3, OP_FP));
    HXREQUIRE_EQ_INT(VM_STEP_TRAPPED, vm_step(&g.cpu, 1, &used));
    HXREQUIRE_EQ_INT(TRAP_ILLEGAL_INSTR, g.cpu.trap_cause);
    fx();
    g.cpu.fcsr = 6u << 5;                          /* but not for an op without rounding */
    emit(R(0x11, 2, 1, 0, 3, OP_FP));              /* fsgnj.d */
    HXREQUIRE(run());
}

/* ============================================================
 *  The CSRs
 * ============================================================ */

HXTEST(fflags_accrue_and_csrs_read_them) {
    fx();
    g.cpu.fregs[1] = BOX(0x3F800000u);
    g.cpu.fregs[2] = BOX(0);
    emit(R(0x0C, 2, 1, RNE, 3, OP_FP));            /* 1/0: DZ */
    emit(R(0x00, 1, 1, RNE, 4, OP_FP));            /* exact: no new flags */
    emit(CSR(0x001, 0, 2, 10));                    /* csrr x10, fflags */
    emit(CSR(0x003, 0, 2, 11));                    /* csrr x11, fcsr */
    emit(CSR(0x001, 0, 1, 12));                    /* csrrw x12, fflags, x0: clears */
    emit(CSR(0x001, 0, 2, 13));                    /* csrr x13, fflags */
    emit(CSR(0x002, RUP, 5, 14));                  /* csrrwi x14, frm, 3 */
    emit(CSR(0x003, 0, 2, 15));                    /* csrr x15, fcsr */
    HXREQUIRE(run());
    HXREQUIRE_EQ_INT(DZ, (int)g.cpu.regs[10]);
    HXREQUIRE_EQ_INT(DZ, (int)g.cpu.regs[11]);
    HXREQUIRE_EQ_INT(DZ, (int)g.cpu.regs[12]);
    HXREQUIRE_EQ_INT(0, (int)g.cpu.regs[13]);
    HXREQUIRE_EQ_INT(0, (int)g.cpu.regs[14]);
    HXREQUIRE_EQ_INT(RUP << 5, (int)g.cpu.regs[15]);
}

HXTEST(fcsr_write_masks_to_8_bits) {
    fx();
    g.cpu.regs[5] = 0xFFFFFFFFu;
    emit(CSR(0x003, 5, 1, 0));                     /* csrw fcsr, x5 */
    emit(CSR(0x002, 0, 2, 6));                     /* csrr x6, frm */
    emit(CSR(0x001, 0, 2, 7));                     /* csrr x7, fflags */
    HXREQUIRE(run());
    HXREQUIRE_EQ_INT(0xFF, (int)g.cpu.fcsr);
    HXREQUIRE_EQ_INT(7, (int)g.cpu.regs[6]);
    HXREQUIRE_EQ_INT(0x1F, (int)g.cpu.regs[7]);
}

/* ============================================================
 *  Compressed forms (RV32 C with F and D)
 * ============================================================ */

HXTEST(compressed_loads_and_stores) {
    fx();
    uint64_t d = 0x3FF8000000000000ull;            /* 1.5 */
    uint32_t s = 0x40400000u;                      /* 3.0f */
    memcpy(g.data + 8, &d, 8);
    memcpy(g.data + 4, &s, 4);
    g.cpu.regs[8] = 0x80000000u;                   /* x8 = s0, a C register */
    g.cpu.regs[2] = 0x80000000u;                   /* sp */
    /* c.fld f9, 8(x8): 001 uimm[5:3]=001 rs1'=000 uimm[7:6]=00 rd'=001 00 */
    emit16((uint16_t)((1u << 13) | (1u << 10) | (0u << 7) | (0u << 5) | (1u << 2) | 0u));
    /* c.flw f10, 4(x8): 011 uimm[5:3]=000 rs1'=000 uimm[2]=1 uimm[6]=0 rd'=010 00 */
    emit16((uint16_t)((3u << 13) | (0u << 10) | (0u << 7) | (1u << 6) | (0u << 5) | (2u << 2) | 0u));
    /* c.fsd f9, 16(x8): 101 uimm[5:3]=010 rs1'=000 uimm[7:6]=00 rs2'=001 00 */
    emit16((uint16_t)((5u << 13) | (2u << 10) | (0u << 7) | (0u << 5) | (1u << 2) | 0u));
    /* c.fsw f10, 24(x8): 111 uimm[5:3]=011 rs1'=000 uimm[2]=0 uimm[6]=0 rs2'=010 00 */
    emit16((uint16_t)((7u << 13) | (3u << 10) | (0u << 7) | (2u << 2) | 0u));
    /* c.fldsp f20, 8(sp): 001 uimm[5]=0 rd=10100 uimm[4:3]=01 uimm[8:6]=000 10 */
    emit16((uint16_t)((1u << 13) | (0u << 12) | (20u << 7) | (1u << 5) | (0u << 2) | 2u));
    /* c.flwsp f0, 4(sp): 011 uimm[5]=0 rd=00000 uimm[4:2]=001 uimm[7:6]=00 10 */
    emit16((uint16_t)((3u << 13) | (0u << 12) | (0u << 7) | (1u << 4) | (0u << 2) | 2u));
    /* c.fsdsp f20, 32(sp): 101 uimm[5:3]=100 uimm[8:6]=000 rs2=10100 10 */
    emit16((uint16_t)((5u << 13) | (4u << 10) | (0u << 7) | (20u << 2) | 2u));
    /* c.fswsp f0, 40(sp): 111 uimm[5:2]=1010 uimm[7:6]=00 rs2=00000 10 */
    emit16((uint16_t)((7u << 13) | (10u << 9) | (0u << 7) | (0u << 2) | 2u));
    HXREQUIRE(run());
    EQ64(d, g.cpu.fregs[9]);
    EQ64(BOX(s), g.cpu.fregs[10]);
    EQ64(d, g.cpu.fregs[20]);
    EQ64(BOX(s), g.cpu.fregs[0]);                  /* f0 is a register like the rest */
    uint64_t d16, d32;
    uint32_t s24, s40;
    memcpy(&d16, g.data + 16, 8);
    memcpy(&s24, g.data + 24, 4);
    memcpy(&d32, g.data + 32, 8);
    memcpy(&s40, g.data + 40, 4);
    EQ64(d, d16);
    HXREQUIRE_EQ_INT((int)s, (int)s24);
    EQ64(d, d32);
    HXREQUIRE_EQ_INT((int)s, (int)s40);
}

/* ============================================================
 *  The count of floating-point operations
 * ============================================================ */

HXTEST(flops_retired_counts_arithmetic) {
    fx();
    emit(R(0x01, 2, 1, RNE, 3, OP_FP));            /* fadd.d: 1 */
    emit(R4(FMADD, 1, 4, 2, 1, RNE, 5));           /* fmadd.d: 2 */
    emit(R(0x11, 2, 1, 0, 6, OP_FP));              /* fsgnj.d: 0 */
    emit(R(0x2D, 0, 1, RNE, 7, OP_FP));            /* fsqrt.d: 1 */
    emit(R(0x51, 2, 1, 1, 8, OP_FP));              /* flt.d: 0 */
    emit(CSR(0xC03, 0, 2, 10));                    /* csrr x10, hpmcounter3: the guest's count */
    emit(CSR(0xC83, 0, 2, 11));
    HXREQUIRE(run());
    HXREQUIRE_EQ_INT(4, (int)g.cpu.flops_retired);
    HXREQUIRE_EQ_INT(7, (int)g.cpu.instructions_retired);
    HXREQUIRE_EQ_INT(4, (int)g.cpu.regs[10]);
    HXREQUIRE_EQ_INT(0, (int)g.cpu.regs[11]);
}

HXTESTS_MAIN()
