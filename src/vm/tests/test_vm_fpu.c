/* Tests for the software IEEE 754 engine (src/vm/vm_fpu.c), against
 * the host's own FPU: on x86-64 Linux, SSE and glibc in each of the
 * four rounding modes C's fenv.h can set (RISC-V's fifth, round to
 * nearest with ties away, gets its own tests), over special values
 * and a few hundred thousand random operands. Results and all five
 * flags must match bit for bit.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "vm_fpu"
#include "hxtests.h"
#include "../vm_fpu.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(__x86_64__) && defined(__linux__)
#  define CROSS_CHECK 1
#  include <fenv.h>
#  if defined(__clang__)
#    pragma STDC FENV_ACCESS ON
#  endif
#else
#  define CROSS_CHECK 0
#endif

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd64(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

static const uint32_t k_spec32[] = {
    0x00000000, 0x80000000, 0x00000001, 0x80000001, 0x007FFFFF, 0x807FFFFF,
    0x00800000, 0x80800000, 0x00800001, 0x3F800000, 0xBF800000, 0x3F800001,
    0x3F7FFFFF, 0x40000000, 0x3F000000, 0x7F7FFFFF, 0xFF7FFFFF, 0x7F800000,
    0xFF800000, 0x7FC00000, 0xFFC00001, 0x7F800001, 0xFF800123, 0x4B800000,
    0x33800000, 0x34000000, 0x00400000, 0x7F000000, 0x01000000, 0x3FFFFFFF,
};
static const uint64_t k_spec64[] = {
    0x0000000000000000ull, 0x8000000000000000ull, 0x0000000000000001ull, 0x8000000000000001ull,
    0x000FFFFFFFFFFFFFull, 0x0010000000000000ull, 0x8010000000000000ull, 0x0010000000000001ull,
    0x3FF0000000000000ull, 0xBFF0000000000000ull, 0x3FF0000000000001ull, 0x3FEFFFFFFFFFFFFFull,
    0x4000000000000000ull, 0x3FE0000000000000ull, 0x7FEFFFFFFFFFFFFFull, 0xFFEFFFFFFFFFFFFFull,
    0x7FF0000000000000ull, 0xFFF0000000000000ull, 0x7FF8000000000000ull, 0xFFF8000000000001ull,
    0x7FF0000000000001ull, 0xFFF0000000000123ull, 0x4340000000000000ull, 0x3CA0000000000000ull,
    0x0008000000000000ull, 0x7FE0000000000000ull, 0x0020000000000000ull, 0x3FFFFFFFFFFFFFFFull,
    0x47EFFFFFE0000000ull, 0x380FFFFFFFFFFFFFull, 0x36A0000000000000ull,
};
#define NSPEC32 (sizeof k_spec32 / sizeof k_spec32[0])
#define NSPEC64 (sizeof k_spec64 / sizeof k_spec64[0])

/* Operands: special values, random bits, and random values close in
 * exponent to another (cancellation, ties, near overflow/underflow). */
static uint32_t pick32(uint32_t near) {
    switch (rnd64() % 5) {
    case 0:  return k_spec32[rnd64() % NSPEC32];
    case 1:  return (uint32_t)rnd64();
    case 2:  return (near & 0xFF800000u) ^ ((uint32_t)rnd64() & 0x807FFFFFu) ^ ((uint32_t)(rnd64() % 3) << 23);
    case 3:  return ((uint32_t)rnd64() & 0x807FFFFFu) | ((uint32_t)(rnd64() % 6) << 23)
                    | ((rnd64() & 1) ? 0x7C000000u : 0);       /* near the ends of the range */
    default: return ((uint32_t)rnd64() & 0x80000FFFu) | 0x3F800000u;   /* few bits set: exact-ish */
    }
}
static uint64_t pick64(uint64_t near) {
    switch (rnd64() % 5) {
    case 0:  return k_spec64[rnd64() % NSPEC64];
    case 1:  return rnd64();
    case 2:  return (near & 0xFFF0000000000000ull) ^ (rnd64() & 0x800FFFFFFFFFFFFFull) ^ ((rnd64() % 3) << 52);
    case 3:  return (rnd64() & 0x800FFFFFFFFFFFFFull) | ((rnd64() % 6) << 52)
                    | ((rnd64() & 1) ? 0x7FA0000000000000ull : 0);
    default: return (rnd64() & 0x8000000000000FFFull) | 0x3FF0000000000000ull;
    }
}

#if CROSS_CHECK

static const int k_modes[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD };

static uint32_t flags_of(int e) {
    return ((e & FE_INVALID) ? FF_NV : 0) | ((e & FE_DIVBYZERO) ? FF_DZ : 0) |
           ((e & FE_OVERFLOW) ? FF_OF : 0) | ((e & FE_UNDERFLOW) ? FF_UF : 0) |
           ((e & FE_INEXACT) ? FF_NX : 0);
}

enum { OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_SQRT, OP_FMA, OP_NOPS };
static const char *const k_names[] = { "add", "sub", "mul", "div", "sqrt", "fma" };

static uint32_t host32(int op, uint32_t a, uint32_t b, uint32_t c, int mode, uint32_t *fl) {
    volatile float x, y, z, r;
    memcpy((void *)&x, &a, 4); memcpy((void *)&y, &b, 4); memcpy((void *)&z, &c, 4);
    fesetround(mode);
    feclearexcept(FE_ALL_EXCEPT);
    switch (op) {
    case OP_ADD:  r = x + y; break;
    case OP_SUB:  r = x - y; break;
    case OP_MUL:  r = x * y; break;
    case OP_DIV:  r = x / y; break;
    case OP_SQRT: r = sqrtf(x); break;
    default:      r = fmaf(x, y, z); break;
    }
    *fl = flags_of(fetestexcept(FE_ALL_EXCEPT));
    fesetround(FE_TONEAREST);
    uint32_t bits;
    float rr = r;
    memcpy(&bits, &rr, 4);
    return (bits & 0x7FFFFFFFu) > 0x7F800000u ? F32_QNAN : bits;
}

static uint64_t host64(int op, uint64_t a, uint64_t b, uint64_t c, int mode, uint32_t *fl) {
    volatile double x, y, z, r;
    memcpy((void *)&x, &a, 8); memcpy((void *)&y, &b, 8); memcpy((void *)&z, &c, 8);
    fesetround(mode);
    feclearexcept(FE_ALL_EXCEPT);
    switch (op) {
    case OP_ADD:  r = x + y; break;
    case OP_SUB:  r = x - y; break;
    case OP_MUL:  r = x * y; break;
    case OP_DIV:  r = x / y; break;
    case OP_SQRT: r = sqrt(x); break;
    default:      r = fma(x, y, z); break;
    }
    *fl = flags_of(fetestexcept(FE_ALL_EXCEPT));
    fesetround(FE_TONEAREST);
    uint64_t bits;
    double rr = r;
    memcpy(&bits, &rr, 8);
    return (bits & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull ? F64_QNAN : bits;
}

static uint32_t soft32(int op, uint32_t a, uint32_t b, uint32_t c, uint32_t rm, uint32_t *fl) {
    *fl = 0;
    switch (op) {
    case OP_ADD:  return sf32_add(a, b, rm, fl);
    case OP_SUB:  return sf32_add(a, b ^ 0x80000000u, rm, fl);
    case OP_MUL:  return sf32_mul(a, b, rm, fl);
    case OP_DIV:  return sf32_div(a, b, rm, fl);
    case OP_SQRT: return sf32_sqrt(a, rm, fl);
    default:      return sf32_fma(a, b, c, rm, fl);
    }
}

static uint64_t soft64(int op, uint64_t a, uint64_t b, uint64_t c, uint32_t rm, uint32_t *fl) {
    *fl = 0;
    switch (op) {
    case OP_ADD:  return sf64_add(a, b, rm, fl);
    case OP_SUB:  return sf64_add(a, b ^ 0x8000000000000000ull, rm, fl);
    case OP_MUL:  return sf64_mul(a, b, rm, fl);
    case OP_DIV:  return sf64_div(a, b, rm, fl);
    case OP_SQRT: return sf64_sqrt(a, rm, fl);
    default:      return sf64_fma(a, b, c, rm, fl);
    }
}

/* fma's invalid for inf*0 + qNaN is RISC-V's rule, not C's: glibc
 * returns the NaN quietly. */
static bool rv_only_invalid(int op, bool d, uint64_t a, uint64_t b, uint64_t c) {
    if (op != OP_FMA) return false;
    uint64_t ma = d ? a & 0x7FFFFFFFFFFFFFFFull : a & 0x7FFFFFFFu;
    uint64_t mb = d ? b & 0x7FFFFFFFFFFFFFFFull : b & 0x7FFFFFFFu;
    uint64_t mc = d ? c & 0x7FFFFFFFFFFFFFFFull : c & 0x7FFFFFFFu;
    uint64_t inf = d ? 0x7FF0000000000000ull : 0x7F800000u;
    return ((ma == inf && mb == 0) || (ma == 0 && mb == inf)) && mc > inf;
}

static int g_reported;

static int check32(int op, uint32_t a, uint32_t b, uint32_t c, int mi) {
    uint32_t hf, sf;
    uint32_t h = host32(op, a, b, c, k_modes[mi], &hf);
    uint32_t s = soft32(op, a, b, c, (uint32_t)mi, &sf);
    if (rv_only_invalid(op, false, a, b, c)) hf |= FF_NV;
    if (h == s && hf == sf) return 0;
    if (g_reported++ < 12)
        printf("  f32 %s rm%d %08x %08x %08x: host %08x/%02x soft %08x/%02x\n",
               k_names[op], mi, a, b, c, h, hf, s, sf);
    return 1;
}

static int check64(int op, uint64_t a, uint64_t b, uint64_t c, int mi) {
    uint32_t hf, sf;
    uint64_t h = host64(op, a, b, c, k_modes[mi], &hf);
    uint64_t s = soft64(op, a, b, c, (uint32_t)mi, &sf);
    if (rv_only_invalid(op, true, a, b, c)) hf |= FF_NV;
    if (h == s && hf == sf) return 0;
    if (g_reported++ < 12)
        printf("  f64 %s rm%d %016llx %016llx %016llx: host %016llx/%02x soft %016llx/%02x\n",
               k_names[op], mi, (unsigned long long)a, (unsigned long long)b, (unsigned long long)c,
               (unsigned long long)h, hf, (unsigned long long)s, sf);
    return 1;
}

HXTEST(f32_ops_match_host_specials) {
    int bad = 0;
    g_reported = 0;
    for (int op = 0; op < OP_NOPS; op++)
        for (int mi = 0; mi < 4; mi++)
            for (unsigned i = 0; i < NSPEC32; i++)
                for (unsigned j = 0; j < NSPEC32; j++)
                    bad += check32(op, k_spec32[i], k_spec32[j], k_spec32[(i * 7 + j) % NSPEC32], mi);
    HXREQUIRE_EQ_INT(0, bad);
}

HXTEST(f64_ops_match_host_specials) {
    int bad = 0;
    g_reported = 0;
    for (int op = 0; op < OP_NOPS; op++)
        for (int mi = 0; mi < 4; mi++)
            for (unsigned i = 0; i < NSPEC64; i++)
                for (unsigned j = 0; j < NSPEC64; j++)
                    bad += check64(op, k_spec64[i], k_spec64[j], k_spec64[(i * 7 + j) % NSPEC64], mi);
    HXREQUIRE_EQ_INT(0, bad);
}

HXTEST(f32_ops_match_host_random) {
    int bad = 0;
    g_reported = 0;
    for (int n = 0; n < 60000; n++) {
        uint32_t a = pick32(0x3F800000u), b = pick32(a), c = pick32(rnd64() & 1 ? a : b);
        for (int op = 0; op < OP_NOPS; op++)
            bad += check32(op, a, b, c, (int)(rnd64() % 4));
    }
    HXREQUIRE_EQ_INT(0, bad);
}

HXTEST(f64_ops_match_host_random) {
    int bad = 0;
    g_reported = 0;
    for (int n = 0; n < 60000; n++) {
        uint64_t a = pick64(0x3FF0000000000000ull), b = pick64(a), c = pick64(rnd64() & 1 ? a : b);
        for (int op = 0; op < OP_NOPS; op++)
            bad += check64(op, a, b, c, (int)(rnd64() % 4));
    }
    HXREQUIRE_EQ_INT(0, bad);
}

/* fma where the product and the addend nearly cancel: the hard case. */
HXTEST(fma_cancellation_matches_host) {
    int bad = 0;
    g_reported = 0;
    for (int n = 0; n < 40000; n++) {
        uint64_t a = pick64(0x3FF0000000000000ull), b = pick64(0x3FF0000000000000ull);
        double x, y, p;
        memcpy(&x, &a, 8); memcpy(&y, &b, 8);
        p = -(x * y);
        uint64_t c;
        memcpy(&c, &p, 8);
        c ^= rnd64() & 7;                     /* within a few ulps of -(a*b) */
        bad += check64(OP_FMA, a, b, c, (int)(rnd64() % 4));
        uint32_t a3 = pick32(0x3F800000u), b3 = pick32(0x3F800000u);
        float x3, y3, p3;
        memcpy(&x3, &a3, 4); memcpy(&y3, &b3, 4);
        p3 = -(x3 * y3);
        uint32_t c3;
        memcpy(&c3, &p3, 4);
        c3 ^= (uint32_t)(rnd64() & 7);
        bad += check32(OP_FMA, a3, b3, c3, (int)(rnd64() % 4));
    }
    HXREQUIRE_EQ_INT(0, bad);
}

HXTEST(conversions_match_host) {
    int bad = 0;
    g_reported = 0;
    for (int n = 0; n < 100000; n++) {
        int mi = (int)(rnd64() % 4);
        uint32_t hf, sf = 0;
        /* f64 -> f32 */
        uint64_t d = pick64(0x3FF0000000000000ull);
        if (rnd64() & 1) d = (d & 0x800FFFFFFFFFFFFFull) | ((uint64_t)(0x380 - 30 + rnd64() % 60) << 52)
                             | ((rnd64() & 1) ? 0ull : 0x0700000000000000ull);
        volatile double vd;
        memcpy((void *)&vd, &d, 8);
        fesetround(k_modes[mi]);
        feclearexcept(FE_ALL_EXCEPT);
        volatile float vf = (float)vd;
        hf = flags_of(fetestexcept(FE_ALL_EXCEPT));
        fesetround(FE_TONEAREST);
        float ff = vf;
        uint32_t h;
        memcpy(&h, &ff, 4);
        if ((h & 0x7FFFFFFFu) > 0x7F800000u) h = F32_QNAN;
        uint32_t s = sf64_to_f32(d, (uint32_t)mi, &sf);
        if (h != s || hf != sf) {
            bad++;
            if (g_reported++ < 12)
                printf("  f64->f32 rm%d %016llx: host %08x/%02x soft %08x/%02x\n", mi,
                       (unsigned long long)d, h, hf, s, sf);
        }
        /* i32 and u32 -> f32 */
        uint32_t v = (uint32_t)rnd64() >> (rnd64() % 32);
        if (rnd64() & 1) v = 0u - v;
        fesetround(k_modes[mi]);
        feclearexcept(FE_ALL_EXCEPT);
        volatile float vi = (float)(int32_t)v;
        volatile float vu = (float)v;
        hf = flags_of(fetestexcept(FE_INEXACT));
        fesetround(FE_TONEAREST);
        float fi = vi, fu = vu;
        uint32_t hi, hu, sfi = 0, sfu = 0;
        memcpy(&hi, &fi, 4);
        memcpy(&hu, &fu, 4);
        uint32_t si = sf32_from_i32(v, false, (uint32_t)mi, &sfi);
        uint32_t su = sf32_from_i32(v, true, (uint32_t)mi, &sfu);
        if (hi != si || hu != su || hf != (sfi | sfu)) {
            bad++;
            if (g_reported++ < 12)
                printf("  i32->f32 rm%d %08x: host %08x %08x/%02x soft %08x %08x/%02x\n",
                       mi, v, hi, hu, hf, si, su, sfi | sfu);
        }
        /* f64 -> i32 in range: rint in the mode */
        double x = (double)(int32_t)(uint32_t)rnd64() / (double)(1u << (rnd64() % 20));
        uint64_t xb;
        memcpy(&xb, &x, 8);
        fesetround(k_modes[mi]);
        double r = rint(x);
        fesetround(FE_TONEAREST);
        if (r >= -2147483648.0 && r <= 2147483647.0) {
            uint32_t f2 = 0;
            uint32_t got = sf64_to_i32(xb, false, (uint32_t)mi, &f2);
            uint32_t want = (uint32_t)(int32_t)r, wantf = r != x ? FF_NX : 0;
            if (got != want || f2 != wantf) {
                bad++;
                if (g_reported++ < 12)
                    printf("  f64->i32 rm%d %.17g: want %08x/%02x soft %08x/%02x\n", mi, x, want, wantf, got, f2);
            }
        }
    }
    HXREQUIRE_EQ_INT(0, bad);
}

#endif /* CROSS_CHECK */

/* ---- Everywhere: the fifth mode, RMM, which C can't set ------------ */

HXTEST(rmm_rounds_ties_away) {
    uint32_t fl = 0;
    /* 1 + 2^-24 is half way between 1 and the next float: RNE gives 1
     * (even), RMM gives 1 + 2^-23 (away). Made by an add: 1 + 2^-24. */
    HXREQUIRE_EQ_INT(0x3F800000, (int)sf32_add(0x3F800000u, 0x33800000u, RM_RNE, &fl));
    HXREQUIRE_EQ_INT(0x3F800001, (int)sf32_add(0x3F800000u, 0x33800000u, RM_RMM, &fl));
    HXREQUIRE_EQ_INT(FF_NX, (int)fl);
    /* negative: away from zero is down */
    HXREQUIRE_EQ_INT((int)0xBF800001u, (int)sf32_add(0xBF800000u, 0xB3800000u, RM_RMM, &fl));
    /* not a tie: RMM rounds to nearest like RNE */
    HXREQUIRE_EQ_INT(0x3F800000, (int)sf32_add(0x3F800000u, 0x33000000u, RM_RMM, &fl));
    /* doubles: 1 + 2^-53 */
    HXREQUIRE(sf64_add(0x3FF0000000000000ull, 0x3CA0000000000000ull, RM_RMM, &fl) == 0x3FF0000000000001ull);
    HXREQUIRE(sf64_add(0x3FF0000000000000ull, 0x3CA0000000000000ull, RM_RNE, &fl) == 0x3FF0000000000000ull);
    /* a tie in the subnormals: 3 * 2^-150 / 2 -> 1.5 * min subnormal */
    fl = 0;
    HXREQUIRE_EQ_INT(0x00000002, (int)sf32_div(0x00000003u, 0x40000000u, RM_RMM, &fl));
    HXREQUIRE_EQ_INT(FF_NX | FF_UF, (int)fl);
    fl = 0;
    HXREQUIRE_EQ_INT(0x00000002, (int)sf32_div(0x00000003u, 0x40000000u, RM_RNE, &fl));   /* 1.5 -> 2, even */
    HXREQUIRE_EQ_INT(0x00000003, (int)sf32_div(0x00000005u, 0x40000000u, RM_RMM, &fl));   /* 2.5 -> 3 */
    HXREQUIRE_EQ_INT(0x00000002, (int)sf32_div(0x00000005u, 0x40000000u, RM_RNE, &fl));   /* 2.5 -> 2, even */
}

HXTEST(rmm_overflow_and_conversions) {
    uint32_t fl = 0;
    HXREQUIRE_EQ_INT(0x7F800000, (int)sf32_mul(0x7F7FFFFFu, 0x40000000u, RM_RMM, &fl));
    HXREQUIRE_EQ_INT(FF_OF | FF_NX, (int)fl);
    fl = 0;
    HXREQUIRE_EQ_INT(3, (int)sf32_to_i32(0x40200000u, false, RM_RMM, &fl));      /* 2.5 -> 3 */
    HXREQUIRE_EQ_INT(-3, (int)sf32_to_i32(0xC0200000u, false, RM_RMM, &fl));     /* -2.5 -> -3 */
    HXREQUIRE_EQ_INT(2, (int)sf32_to_i32(0x40200000u, false, RM_RNE, &fl));      /* 2.5 -> 2 */
    HXREQUIRE_EQ_INT(FF_NX, (int)fl);
}

/* Underflow is detected after rounding: a result just under 2^-126
 * that rounds up to it is not tiny, so no UF (only NX). */
HXTEST(underflow_tininess_after_rounding) {
    uint32_t fl = 0;
    /* (2^-126 - 2^-150) as a double, to float: halfway between the
     * largest subnormal and 2^-126; RNE rounds up to 2^-126. */
    uint64_t d = 0x380FFFFFF0000000ull;
    HXREQUIRE_EQ_INT(0x00800000, (int)sf64_to_f32(d, RM_RNE, &fl));
    HXREQUIRE_EQ_INT(FF_NX, (int)fl);
    fl = 0;
    HXREQUIRE_EQ_INT(0x007FFFFF, (int)sf64_to_f32(d, RM_RTZ, &fl));
    HXREQUIRE_EQ_INT(FF_NX | FF_UF, (int)fl);
}

HXTESTS_MAIN()
