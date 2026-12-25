/* ============================================================
 *  vm_fpu.h — the interpreter's F and D extensions (internal)
 *
 *  Two ways to compute an operation, with the same bits either way:
 *
 *    - The host's own FPU, for round to nearest even (what compiled
 *      code uses, unless it changes frm): an SSE or VFP add is an
 *      IEEE 754 add. Its exception flags accumulate in the host's
 *      own status register, and vm_fpu_host_take moves them into
 *      fcsr at the end of each vm_step and whenever the guest reads
 *      fflags. A NaN result becomes RISC-V's canonical NaN.
 *    - A software IEEE 754 engine (vm_fpu.c) for every other
 *      rounding mode, the hosts without a hardware FPU (or without
 *      double precision, as the Cortex-M4), and fused multiply-add
 *      where the host has no FMA instruction. Its flags are exact.
 *
 *  So a guest gets the same results and flags on a PC as on a
 *  Cortex-M7. One flag needs help on ARM: its FPU detects underflow
 *  before rounding, RISC-V (and x86) after, so a result just under the
 *  smallest normal that rounds up to it would set UF on ARM only. An
 *  add or subtract that underflows is always exact, and a square root
 *  never does, so only a multiply, divide or fused multiply-add can
 *  differ, and only with a result in the subnormal range: on ARM those
 *  take UF from the software engine (VM_FPU_UF_FIXUP), and the host's
 *  own UF is ignored.
 *
 *  For conformance the host must keep subnormals (no flush to zero:
 *  FPSCR.FZ and MXCSR's FTZ and DAZ off, their reset state), and
 *  compile with SSE on x86 (no x87 excess precision) and without
 *  contracting a*b+c (this file's pragma; c11 mode for GCC).
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef VM_FPU_H
#define VM_FPU_H

#include "vm/vm_core.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#if defined(__clang__)
#  pragma STDC FP_CONTRACT OFF
#endif

enum { FF_NX = 1, FF_UF = 2, FF_OF = 4, FF_DZ = 8, FF_NV = 16 };
enum { RM_RNE = 0, RM_RTZ = 1, RM_RDN = 2, RM_RUP = 3, RM_RMM = 4, RM_DYN = 7 };

#define F32_QNAN 0x7FC00000u
#define F64_QNAN 0x7FF8000000000000ull
#define F32_BOX  0xFFFFFFFF00000000ull

#define VM_FRM(cpu) (((cpu)->fcsr >> 5) & 7u)

/* ---- What the host's FPU can do ------------------------------------ */

#if defined(VM_FPU_SOFT_ONLY)
#  define VM_FPU_HOST_F32 0
#  define VM_FPU_HOST_F64 0
#elif defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64) || \
      (defined(__i386__) && defined(__SSE2_MATH__))
#  define VM_FPU_HOST_F32 1
#  define VM_FPU_HOST_F64 1
#elif defined(__arm__) && defined(__ARM_FP) && !defined(__SOFTFP__)
#  define VM_FPU_HOST_F32 ((__ARM_FP & 4) != 0)
#  define VM_FPU_HOST_F64 ((__ARM_FP & 8) != 0)
#else
#  define VM_FPU_HOST_F32 0
#  define VM_FPU_HOST_F64 0
#endif

/* A fused multiply-add instruction (rounding once) on the host: else
 * fma() may be a library's emulation, so the software engine does it. */
#if defined(__FMA__) || defined(__ARM_FEATURE_FMA) || defined(__aarch64__)
#  define VM_FPU_HOST_FMA32 VM_FPU_HOST_F32
#  define VM_FPU_HOST_FMA64 VM_FPU_HOST_F64
#else
#  define VM_FPU_HOST_FMA32 0
#  define VM_FPU_HOST_FMA64 0
#endif

/* fma and sqrt without errno: clang lowers __builtin_fma to a call to
 * libm's fma unless errno is off (and __builtin_sqrt keeps a call to
 * sqrt for a negative argument), and the elementwise builtins to the
 * FPU's own instruction (VFMA and VSQRT on the Cortex-M7). */
#if defined(__clang__) && defined(__has_builtin)
#  if __has_builtin(__builtin_elementwise_fma)
#    define VM_FPU_FMAF(x, y, z) __builtin_elementwise_fma((x), (y), (z))
#    define VM_FPU_FMA(x, y, z)  __builtin_elementwise_fma((x), (y), (z))
#  endif
#endif
#if defined(__clang__) && defined(__has_builtin)
#  if __has_builtin(__builtin_elementwise_sqrt)    /* the same for sqrt: VSQRT, no libm */
#    define VM_FPU_SQRTF(x) __builtin_elementwise_sqrt(x)
#    define VM_FPU_SQRT(x)  __builtin_elementwise_sqrt(x)
#  endif
#endif
#ifndef VM_FPU_SQRT
#  define VM_FPU_SQRTF(x) __builtin_sqrtf(x)
#  define VM_FPU_SQRT(x)  __builtin_sqrt(x)
#endif
#ifndef VM_FPU_FMA
#  define VM_FPU_FMAF(x, y, z) __builtin_fmaf((x), (y), (z))
#  define VM_FPU_FMA(x, y, z)  __builtin_fma((x), (y), (z))
#endif

#if (defined(__arm__) || defined(__aarch64__)) && (VM_FPU_HOST_F32 || VM_FPU_HOST_F64)
#  define VM_FPU_UF_FIXUP 1
#else
#  define VM_FPU_UF_FIXUP 0
#endif

/* The host FPU's accrued exception flags: cleared, and taken (returned
 * as RISC-V's fflags, and cleared). vm_fpu.c. */
void     vm_fpu_host_clear(void);
uint32_t vm_fpu_host_take(void);

/* ---- The software engine (vm_fpu.c): raw bits in and out, any
 * rounding mode 0..4, flags ORed into *fl --------------------------- */

uint32_t sf32_add(uint32_t a, uint32_t b, uint32_t rm, uint32_t *fl);
uint32_t sf32_mul(uint32_t a, uint32_t b, uint32_t rm, uint32_t *fl);
uint32_t sf32_div(uint32_t a, uint32_t b, uint32_t rm, uint32_t *fl);
uint32_t sf32_sqrt(uint32_t a, uint32_t rm, uint32_t *fl);
uint32_t sf32_fma(uint32_t a, uint32_t b, uint32_t c, uint32_t rm, uint32_t *fl);
uint64_t sf64_add(uint64_t a, uint64_t b, uint32_t rm, uint32_t *fl);
uint64_t sf64_mul(uint64_t a, uint64_t b, uint32_t rm, uint32_t *fl);
uint64_t sf64_div(uint64_t a, uint64_t b, uint32_t rm, uint32_t *fl);
uint64_t sf64_sqrt(uint64_t a, uint32_t rm, uint32_t *fl);
uint64_t sf64_fma(uint64_t a, uint64_t b, uint64_t c, uint32_t rm, uint32_t *fl);
uint64_t sf32_to_f64(uint32_t a, uint32_t *fl);
uint32_t sf64_to_f32(uint64_t a, uint32_t rm, uint32_t *fl);
/* To a 32-bit integer, saturating (NaN gives the largest), and back. */
uint32_t sf32_to_i32(uint32_t a, bool is_unsigned, uint32_t rm, uint32_t *fl);
uint32_t sf64_to_i32(uint64_t a, bool is_unsigned, uint32_t rm, uint32_t *fl);
uint32_t sf32_from_i32(uint32_t v, bool is_unsigned, uint32_t rm, uint32_t *fl);
uint64_t sf64_from_i32(uint32_t v, bool is_unsigned, uint32_t rm, uint32_t *fl);

/* OP-FP (0x53) and the fused multiply-adds (0x43, 0x47, 0x4B, 0x4F):
 * execute_one's half for them. True if retired (pc advanced), false
 * with TRAP_ILLEGAL_INSTR set. */
bool vm_fpu_execute(VmCpu *cpu, uint32_t insn, uint32_t insn_size);

/* ---- Register access ----------------------------------------------- */

/* A single from a register: its low half if NaN-boxed, else the
 * canonical NaN. */
static inline uint32_t fpu_unbox(uint64_t v) {
    return (v >> 32) == 0xFFFFFFFFu ? (uint32_t)v : F32_QNAN;
}

static inline uint64_t fpu_box(uint32_t v) { return F32_BOX | v; }

/* The host FPU computes only on the path that asked for it. A compiler
 * that assumes nobody reads the FPU's flags may compute an operation
 * where it isn't needed and throw the result away (clang does: both of
 * an if's conversions, then a select), and the flags it raises would
 * reach the guest's fflags. An empty asm volatile on the operands' bits
 * pins each operation to its path: the asm runs only there, and the
 * operation needs what it outputs. (#pragma STDC FENV_ACCESS would say
 * the same, but clang ignores it for ARM.) */
#if defined(__GNUC__)
#  define VM_FPU_PIN(v) __asm__ volatile("" : "+r"(v))
#else
#  define VM_FPU_PIN(v) ((void)0)
#endif

/* ---- The basic operations, host or software ------------------------
 * rm is resolved (0..4). The host computes round to nearest even only. */

enum { FOP_ADD, FOP_SUB, FOP_MUL, FOP_DIV };

static inline uint32_t fpu_op_s(VmCpu *cpu, int op, uint32_t a, uint32_t b, uint32_t rm) {
#if VM_FPU_HOST_F32
    if (rm == RM_RNE) {
        float x, y, r;
        VM_FPU_PIN(a);
        VM_FPU_PIN(b);
        memcpy(&x, &a, 4);
        memcpy(&y, &b, 4);
        switch (op) {
        case FOP_ADD: r = x + y; break;
        case FOP_SUB: r = x - y; break;
        case FOP_MUL: r = x * y; break;
        default:      r = x / y; break;
        }
        uint32_t bits;
        memcpy(&bits, &r, 4);
#if VM_FPU_UF_FIXUP
        if (op >= FOP_MUL && (bits & 0x7F800000u) <= 0x00800000u && (a & 0x7FFFFFFFu) && (b & 0x7FFFFFFFu)) {
            uint32_t t = 0;
            (void)(op == FOP_MUL ? sf32_mul(a, b, RM_RNE, &t) : sf32_div(a, b, RM_RNE, &t));
            cpu->fcsr |= t & FF_UF;
        }
#endif
        return (bits & 0x7FFFFFFFu) > 0x7F800000u ? F32_QNAN : bits;
    }
#endif
    switch (op) {
    case FOP_ADD: return sf32_add(a, b, rm, &cpu->fcsr);
    case FOP_SUB: return sf32_add(a, b ^ 0x80000000u, rm, &cpu->fcsr);
    case FOP_MUL: return sf32_mul(a, b, rm, &cpu->fcsr);
    default:      return sf32_div(a, b, rm, &cpu->fcsr);
    }
}

static inline uint64_t fpu_op_d(VmCpu *cpu, int op, uint64_t a, uint64_t b, uint32_t rm) {
#if VM_FPU_HOST_F64
    if (rm == RM_RNE) {
        double x, y, r;
        VM_FPU_PIN(a);
        VM_FPU_PIN(b);
        memcpy(&x, &a, 8);
        memcpy(&y, &b, 8);
        switch (op) {
        case FOP_ADD: r = x + y; break;
        case FOP_SUB: r = x - y; break;
        case FOP_MUL: r = x * y; break;
        default:      r = x / y; break;
        }
        uint64_t bits;
        memcpy(&bits, &r, 8);
#if VM_FPU_UF_FIXUP
        if (op >= FOP_MUL && (bits & 0x7FF0000000000000ull) <= 0x0010000000000000ull &&
            (a & 0x7FFFFFFFFFFFFFFFull) && (b & 0x7FFFFFFFFFFFFFFFull)) {
            uint32_t t = 0;
            (void)(op == FOP_MUL ? sf64_mul(a, b, RM_RNE, &t) : sf64_div(a, b, RM_RNE, &t));
            cpu->fcsr |= t & FF_UF;
        }
#endif
        return (bits & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull ? F64_QNAN : bits;
    }
#endif
    switch (op) {
    case FOP_ADD: return sf64_add(a, b, rm, &cpu->fcsr);
    case FOP_SUB: return sf64_add(a, b ^ 0x8000000000000000ull, rm, &cpu->fcsr);
    case FOP_MUL: return sf64_mul(a, b, rm, &cpu->fcsr);
    default:      return sf64_div(a, b, rm, &cpu->fcsr);
    }
}

/* a*b+c, rounded once; the caller flips signs for FMSUB, FNMSUB and
 * FNMADD. A NaN result is redone in software: whether inf*0+qNaN
 * signals invalid (RISC-V says it does) varies between FPUs. */
static inline uint32_t fpu_fma_s(VmCpu *cpu, uint32_t a, uint32_t b, uint32_t c, uint32_t rm) {
#if VM_FPU_HOST_FMA32
    if (rm == RM_RNE) {
        float x, y, z, r;
        VM_FPU_PIN(a);
        VM_FPU_PIN(b);
        VM_FPU_PIN(c);
        memcpy(&x, &a, 4);
        memcpy(&y, &b, 4);
        memcpy(&z, &c, 4);
        r = VM_FPU_FMAF(x, y, z);
        uint32_t bits;
        memcpy(&bits, &r, 4);
#if VM_FPU_UF_FIXUP
        if ((bits & 0x7F800000u) <= 0x00800000u && (a & 0x7FFFFFFFu) && (b & 0x7FFFFFFFu)) {
            uint32_t t = 0;
            (void)sf32_fma(a, b, c, RM_RNE, &t);
            cpu->fcsr |= t & FF_UF;
        }
#endif
        if ((bits & 0x7FFFFFFFu) <= 0x7F800000u) return bits;
    }
#endif
    return sf32_fma(a, b, c, rm, &cpu->fcsr);
}

static inline uint64_t fpu_fma_d(VmCpu *cpu, uint64_t a, uint64_t b, uint64_t c, uint32_t rm) {
#if VM_FPU_HOST_FMA64
    if (rm == RM_RNE) {
        double x, y, z, r;
        VM_FPU_PIN(a);
        VM_FPU_PIN(b);
        VM_FPU_PIN(c);
        memcpy(&x, &a, 8);
        memcpy(&y, &b, 8);
        memcpy(&z, &c, 8);
        r = VM_FPU_FMA(x, y, z);
        uint64_t bits;
        memcpy(&bits, &r, 8);
#if VM_FPU_UF_FIXUP
        if ((bits & 0x7FF0000000000000ull) <= 0x0010000000000000ull &&
            (a & 0x7FFFFFFFFFFFFFFFull) && (b & 0x7FFFFFFFFFFFFFFFull)) {
            uint32_t t = 0;
            (void)sf64_fma(a, b, c, RM_RNE, &t);
            cpu->fcsr |= t & FF_UF;
        }
#endif
        if ((bits & 0x7FFFFFFFFFFFFFFFull) <= 0x7FF0000000000000ull) return bits;
    }
#endif
    return sf64_fma(a, b, c, rm, &cpu->fcsr);
}

#endif /* VM_FPU_H */
