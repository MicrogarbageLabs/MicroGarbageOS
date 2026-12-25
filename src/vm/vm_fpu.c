/* ============================================================
 *  vm_fpu.c — see vm_fpu.h. The software IEEE 754 engine, the host
 *  FPU's flags, and OP-FP and the fused multiply-adds.
 *
 *  The engine works on one unpacked form for both precisions: a sign,
 *  an unbiased exponent, and a 64-bit significand with its leading 1
 *  at bit 62, so value = sig * 2^(exp - 62). Each operation computes
 *  its result exactly, or exactly enough (the bits below the rounding
 *  point folded into a sticky bit 0), and round_pack rounds it once.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "vm_fpu.h"

#if VM_FPU_HOST_F32 || VM_FPU_HOST_F64
#  if !(defined(__arm__) && defined(__ARM_FP))
#    include <fenv.h>
#  endif
#endif

/* ============================================================
 *  The host FPU's flags
 * ============================================================ */

#if !(VM_FPU_HOST_F32 || VM_FPU_HOST_F64)

void     vm_fpu_host_clear(void) {}
uint32_t vm_fpu_host_take(void) { return 0; }

#elif defined(__arm__) && defined(__ARM_FP)

/* FPSCR's cumulative flags: IOC 0, DZC 1, OFC 2, UFC 3, IXC 4, IDC 7. */
static inline uint32_t fpscr_get(void) {
    uint32_t v;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    return v;
}
static inline void fpscr_set(uint32_t v) { __asm__ volatile("vmsr fpscr, %0" : : "r"(v)); }

void vm_fpu_host_clear(void) { fpscr_set(fpscr_get() & ~0x9Fu); }

uint32_t vm_fpu_host_take(void) {
    uint32_t v = fpscr_get();
    if (!(v & 0x1Fu)) return 0;
    fpscr_set(v & ~0x9Fu);
    /* UFC left out: ARM's tininess is before rounding (vm_fpu.h) */
    return ((v & 1u) ? FF_NV : 0) | ((v & 2u) ? FF_DZ : 0) | ((v & 4u) ? FF_OF : 0) |
           ((v & 16u) ? FF_NX : 0);
}

#else

void vm_fpu_host_clear(void) { feclearexcept(FE_ALL_EXCEPT); }

uint32_t vm_fpu_host_take(void) {
    int e = fetestexcept(FE_INVALID | FE_DIVBYZERO | FE_OVERFLOW | FE_UNDERFLOW | FE_INEXACT);
    if (!e) return 0;
    feclearexcept(FE_ALL_EXCEPT);
    return ((e & FE_INVALID) ? FF_NV : 0) | ((e & FE_DIVBYZERO) ? FF_DZ : 0) |
           ((e & FE_OVERFLOW) ? FF_OF : 0) | ((e & FE_UNDERFLOW) ? FF_UF : 0) |
           ((e & FE_INEXACT) ? FF_NX : 0);
}

#endif

/* ============================================================
 *  Integer helpers: 64-bit shifts with a sticky bit, and 128 bits
 * ============================================================ */

static inline int clz64(uint64_t v) {
#if defined(__GNUC__)
    return v ? __builtin_clzll(v) : 64;
#else
    int n = 0;
    if (!v) return 64;
    while (!(v & 0x8000000000000000ull)) { v <<= 1; n++; }
    return n;
#endif
}

/* v >> n, with any 1s shifted out ORed into bit 0. */
static inline uint64_t jam64(uint64_t v, uint32_t n) {
    if (n == 0) return v;
    if (n >= 64) return v != 0;
    return (v >> n) | ((v << (64 - n)) != 0);
}

typedef struct { uint64_t hi, lo; } U128;

static U128 mul64(uint64_t a, uint64_t b) {
    uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    U128 r = { p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32), (mid << 32) | (uint32_t)p00 };
    return r;
}

static U128 jam128(U128 x, uint32_t n) {
    U128 r;
    if (n == 0) return x;
    if (n < 64) {
        r.hi = x.hi >> n;
        r.lo = (x.lo >> n) | (x.hi << (64 - n)) | ((x.lo << (64 - n)) != 0);
    } else if (n < 128) {
        uint32_t m = n - 64;
        r.hi = 0;
        r.lo = (m ? x.hi >> m : x.hi) |
               ((x.lo != 0) || (m && (x.hi << (64 - m)) != 0));
    } else {
        r.hi = 0;
        r.lo = (x.hi | x.lo) != 0;
    }
    return r;
}

static inline U128 shl128(U128 x, uint32_t n) {
    if (n == 0) return x;
    U128 r;
    if (n < 64) { r.hi = (x.hi << n) | (x.lo >> (64 - n)); r.lo = x.lo << n; }
    else        { r.hi = x.lo << (n - 64); r.lo = 0; }
    return r;
}

static inline U128 shr128(U128 x, uint32_t n) {     /* n < 64 */
    if (n == 0) return x;
    U128 r = { x.hi >> n, (x.lo >> n) | (x.hi << (64 - n)) };
    return r;
}

static inline U128 add128(U128 a, U128 b) {
    U128 r = { a.hi + b.hi, a.lo + b.lo };
    r.hi += r.lo < a.lo;
    return r;
}

static inline U128 sub128(U128 a, U128 b) {
    U128 r = { a.hi - b.hi - (a.lo < b.lo), a.lo - b.lo };
    return r;
}

static inline bool ge128(U128 a, U128 b) { return a.hi > b.hi || (a.hi == b.hi && a.lo >= b.lo); }
static inline bool is0_128(U128 a) { return !(a.hi | a.lo); }
static inline int clz128(U128 a) { return a.hi ? clz64(a.hi) : 64 + clz64(a.lo); }

/* ============================================================
 *  Formats, unpacking and rounding
 * ============================================================ */

typedef struct {
    int      m;        /* fraction bits: 23 or 52 */
    int      ebits;    /* exponent bits: 8 or 11 */
    int32_t  bias;
    uint32_t emax;     /* the all-ones exponent: inf and NaN */
    uint64_t qnan;     /* RISC-V's canonical NaN */
} Fmt;

static const Fmt k_f32 = { 23, 8, 127, 0xFFu, F32_QNAN };
static const Fmt k_f64 = { 52, 11, 1023, 0x7FFu, F64_QNAN };

enum { C_ZERO, C_NUM, C_INF, C_QNAN, C_SNAN };

typedef struct {
    int      sign, cls;
    int32_t  exp;
    uint64_t sig;      /* leading 1 at bit 62 (C_NUM only) */
} Unp;

static Unp unpack(uint64_t bits, const Fmt *f) {
    Unp u;
    uint32_t e     = (uint32_t)(bits >> f->m) & f->emax;
    uint64_t frac  = bits & ((1ull << f->m) - 1);
    u.sign = (int)((bits >> (f->m + f->ebits)) & 1u);
    u.exp  = 0;
    u.sig  = 0;
    if (e == f->emax) {
        u.cls = !frac ? C_INF : ((frac >> (f->m - 1)) & 1u) ? C_QNAN : C_SNAN;
    } else if (e == 0 && !frac) {
        u.cls = C_ZERO;
    } else if (e) {
        u.cls = C_NUM;
        u.sig = (frac | (1ull << f->m)) << (62 - f->m);
        u.exp = (int32_t)e - f->bias;
    } else {                               /* subnormal: normalize */
        int sh = clz64(frac) - 1;
        u.cls = C_NUM;
        u.sig = frac << sh;
        u.exp = 1 - f->bias - (sh - (62 - f->m));
    }
    return u;
}

static inline uint64_t sign_bit(int sign, const Fmt *f) { return (uint64_t)sign << (f->m + f->ebits); }
static inline uint64_t pack_inf(int sign, const Fmt *f) { return sign_bit(sign, f) | ((uint64_t)f->emax << f->m); }
static inline uint64_t pack_zero(int sign, const Fmt *f) { return sign_bit(sign, f); }

/* v >> k, rounded by rm, for a value of the given sign. */
static uint64_t rnd_shift(uint64_t v, uint32_t k, int sign, uint32_t rm, bool *inexact) {
    if (k >= 64) {                         /* v < 2^63: under half of the result's 1 */
        *inexact = v != 0;
        return (v && ((rm == RM_RDN && sign) || (rm == RM_RUP && !sign))) ? 1u : 0u;
    }
    uint64_t q = v >> k, rem = v & ((1ull << k) - 1), half = 1ull << (k - 1);
    bool inc;
    switch (rm) {
    case RM_RNE: inc = rem > half || (rem == half && (q & 1u)); break;
    case RM_RTZ: inc = false; break;
    case RM_RDN: inc = rem && sign; break;
    case RM_RUP: inc = rem && !sign; break;
    default:     inc = rem >= half; break; /* RM_RMM */
    }
    *inexact = rem != 0;
    return q + inc;
}

/* Rounds sign * sig * 2^(exp - 62), sig's leading 1 at bit 62, to the
 * format: overflow, subnormals and underflow included. Underflow's
 * tininess is detected after rounding, as RISC-V does. */
static uint64_t round_pack(int sign, int32_t exp, uint64_t sig, const Fmt *f, uint32_t rm, uint32_t *fl) {
    const uint32_t k = 62u - (uint32_t)f->m;
    const uint64_t s = sign_bit(sign, f);
    int32_t e = exp + f->bias;
    bool inexact;

    if (e <= 0) {
        bool tiny = true;
        if (e == 0) {                      /* tiny unless it rounds up to 2^emin */
            bool ix;
            tiny = !(rnd_shift(sig, k, sign, rm, &ix) >> (f->m + 1));
        }
        uint64_t m = rnd_shift(jam64(sig, (uint32_t)(1 - e)), k, sign, rm, &inexact);
        if (inexact) *fl |= FF_NX | (tiny ? FF_UF : 0u);
        return s | m;                      /* m == 2^m: the smallest normal, exponent field 1 */
    }
    uint64_t m = rnd_shift(sig, k, sign, rm, &inexact);
    if (m >> (f->m + 1)) { m >>= 1; e++; }
    if (e >= (int32_t)f->emax) {
        *fl |= FF_OF | FF_NX;
        bool to_inf = rm == RM_RNE || rm == RM_RMM || (rm == RM_RDN && sign) || (rm == RM_RUP && !sign);
        return to_inf ? pack_inf(sign, f)
                      : s | ((uint64_t)(f->emax - 1) << f->m) | ((1ull << f->m) - 1);
    }
    if (inexact) *fl |= FF_NX;
    return s | ((uint64_t)e << f->m) | (m & ((1ull << f->m) - 1));
}

static inline bool is_nan(const Unp *u) { return u->cls >= C_QNAN; }

/* ============================================================
 *  The operations
 * ============================================================ */

static uint64_t g_add(uint64_t A, uint64_t B, const Fmt *f, uint32_t rm, uint32_t *fl) {
    Unp a = unpack(A, f), b = unpack(B, f);
    if (is_nan(&a) || is_nan(&b)) {
        if (a.cls == C_SNAN || b.cls == C_SNAN) *fl |= FF_NV;
        return f->qnan;
    }
    if (a.cls == C_INF || b.cls == C_INF) {
        if (a.cls == C_INF && b.cls == C_INF && a.sign != b.sign) { *fl |= FF_NV; return f->qnan; }
        return a.cls == C_INF ? A : B;
    }
    if (a.cls == C_ZERO && b.cls == C_ZERO)
        return pack_zero(a.sign == b.sign ? a.sign : rm == RM_RDN, f);
    if (a.cls == C_ZERO) return B;
    if (b.cls == C_ZERO) return A;

    if (a.exp < b.exp || (a.exp == b.exp && a.sig < b.sig)) { Unp t = a; a = b; b = t; }
    uint64_t bs = jam64(b.sig, (uint32_t)(a.exp - b.exp));
    uint64_t s;
    if (a.sign == b.sign) {
        s = a.sig + bs;
        if (s >> 63) { s = jam64(s, 1); a.exp++; }
    } else {
        s = a.sig - bs;                    /* exact when it cancels: see the header */
        if (!s) return pack_zero(rm == RM_RDN, f);
        int sh = clz64(s) - 1;
        s <<= sh;
        a.exp -= sh;
    }
    return round_pack(a.sign, a.exp, s, f, rm, fl);
}

static uint64_t g_mul(uint64_t A, uint64_t B, const Fmt *f, uint32_t rm, uint32_t *fl) {
    Unp a = unpack(A, f), b = unpack(B, f);
    int sign = a.sign ^ b.sign;
    if (is_nan(&a) || is_nan(&b)) {
        if (a.cls == C_SNAN || b.cls == C_SNAN) *fl |= FF_NV;
        return f->qnan;
    }
    if (a.cls == C_INF || b.cls == C_INF) {
        if (a.cls == C_ZERO || b.cls == C_ZERO) { *fl |= FF_NV; return f->qnan; }
        return pack_inf(sign, f);
    }
    if (a.cls == C_ZERO || b.cls == C_ZERO) return pack_zero(sign, f);
    U128 p = mul64(a.sig, b.sig);          /* in [2^124, 2^126) */
    int32_t exp = a.exp + b.exp;
    uint64_t sig;
    if (p.hi >> 61) { sig = jam128(p, 63).lo; exp++; }
    else            { sig = jam128(p, 62).lo; }
    return round_pack(sign, exp, sig, f, rm, fl);
}

static uint64_t g_div(uint64_t A, uint64_t B, const Fmt *f, uint32_t rm, uint32_t *fl) {
    Unp a = unpack(A, f), b = unpack(B, f);
    int sign = a.sign ^ b.sign;
    if (is_nan(&a) || is_nan(&b)) {
        if (a.cls == C_SNAN || b.cls == C_SNAN) *fl |= FF_NV;
        return f->qnan;
    }
    if (a.cls == C_INF) {
        if (b.cls == C_INF) { *fl |= FF_NV; return f->qnan; }
        return pack_inf(sign, f);
    }
    if (b.cls == C_INF) return pack_zero(sign, f);
    if (b.cls == C_ZERO) {
        if (a.cls == C_ZERO) { *fl |= FF_NV; return f->qnan; }
        *fl |= FF_DZ;
        return pack_inf(sign, f);
    }
    if (a.cls == C_ZERO) return pack_zero(sign, f);

    uint64_t r = a.sig, d = b.sig, q = 0;
    int32_t exp = a.exp - b.exp;
    if (r < d) { r <<= 1; exp--; }
    for (int i = 0; i < 63; i++) {         /* the quotient in [1, 2), a bit at a time */
        q <<= 1;
        if (r >= d) { r -= d; q |= 1u; }
        r <<= 1;
    }
    return round_pack(sign, exp, q | (r != 0), f, rm, fl);
}

static uint64_t g_sqrt(uint64_t A, const Fmt *f, uint32_t rm, uint32_t *fl) {
    Unp a = unpack(A, f);
    if (is_nan(&a)) {
        if (a.cls == C_SNAN) *fl |= FF_NV;
        return f->qnan;
    }
    if (a.cls == C_ZERO) return A;         /* sqrt(-0) is -0 */
    if (a.sign) { *fl |= FF_NV; return f->qnan; }
    if (a.cls == C_INF) return A;

    /* The root of sig * 2^62 (exp even) or sig * 2^63 (odd), to a
     * 63-bit integer with its leading 1 at bit 62. */
    U128 num = { a.sig >> 2, a.sig << 62 };
    int32_t exp = a.exp / 2;
    if (a.exp & 1) { num = shl128(num, 1); exp = (a.exp - 1) / 2; }
    U128 res = { 0, 0 }, bit = { 1ull << 60, 0 };   /* 2^124 */
    while (!is0_128(bit)) {
        U128 t = add128(res, bit);
        if (ge128(num, t)) {
            num = sub128(num, t);
            res = add128(shr128(res, 1), bit);
        } else {
            res = shr128(res, 1);
        }
        bit = shr128(bit, 2);
    }
    return round_pack(0, exp, res.lo | !is0_128(num), f, rm, fl);
}

static uint64_t g_fma(uint64_t A, uint64_t B, uint64_t C, const Fmt *f, uint32_t rm, uint32_t *fl) {
    Unp a = unpack(A, f), b = unpack(B, f), c = unpack(C, f);
    bool inf_times_0 = (a.cls == C_INF && b.cls == C_ZERO) || (a.cls == C_ZERO && b.cls == C_INF);
    if (is_nan(&a) || is_nan(&b) || is_nan(&c) || inf_times_0) {
        /* RISC-V: inf * 0 is invalid even when the addend is a quiet NaN. */
        if (a.cls == C_SNAN || b.cls == C_SNAN || c.cls == C_SNAN || inf_times_0) *fl |= FF_NV;
        return f->qnan;
    }
    int ps = a.sign ^ b.sign;
    if (a.cls == C_INF || b.cls == C_INF) {
        if (c.cls == C_INF && c.sign != ps) { *fl |= FF_NV; return f->qnan; }
        return pack_inf(ps, f);
    }
    if (c.cls == C_INF) return C;
    if (a.cls == C_ZERO || b.cls == C_ZERO) {
        if (c.cls == C_ZERO) return pack_zero(ps == c.sign ? ps : rm == RM_RDN, f);
        return C;
    }

    /* The exact product, leading 1 at bit 125: value = P * 2^(ep - 125). */
    U128 P = mul64(a.sig, b.sig);
    int32_t ep = a.exp + b.exp;
    if (P.hi >> 61) ep++;
    else            P = shl128(P, 1);
    if (c.cls == C_ZERO) return round_pack(ps, ep, jam128(P, 63).lo, f, rm, fl);

    /* The addend the same way: c.sig << 63. */
    U128 Cv = { c.sig >> 1, c.sig << 63 };
    int32_t ec = c.exp;
    U128 big = P, small = Cv;
    int32_t eb = ep, es = ec;
    int sb = ps, ss = c.sign;
    if (ec > ep || (ec == ep && ge128(Cv, P))) {
        big = Cv; small = P; eb = ec; es = ep; sb = c.sign; ss = ps;
    }
    small = jam128(small, (uint32_t)(eb - es) > 200u ? 200u : (uint32_t)(eb - es));
    U128 S;
    if (sb == ss) {
        S = add128(big, small);
        if (S.hi >> 62) { S = jam128(S, 1); eb++; }
    } else {
        S = sub128(big, small);
        if (is0_128(S)) return pack_zero(rm == RM_RDN, f);
        int sh = clz128(S) - 2;
        S = shl128(S, (uint32_t)sh);
        eb -= sh;
    }
    return round_pack(sb, eb, jam128(S, 63).lo, f, rm, fl);
}

static uint32_t g_to_i32(uint64_t A, const Fmt *f, bool uns, uint32_t rm, uint32_t *fl) {
    Unp a = unpack(A, f);
    if (is_nan(&a)) { *fl |= FF_NV; return uns ? 0xFFFFFFFFu : 0x7FFFFFFFu; }
    if (a.cls == C_ZERO) return 0;
    uint32_t sat = uns ? (a.sign ? 0u : 0xFFFFFFFFu) : (a.sign ? 0x80000000u : 0x7FFFFFFFu);
    if (a.cls == C_INF || a.exp > 32) { *fl |= FF_NV; return sat; }
    bool ix;
    uint64_t m = rnd_shift(a.sig, (uint32_t)(62 - a.exp), a.sign, rm, &ix);   /* < 2^34 */
    if (uns) {
        if (a.sign && m) { *fl |= FF_NV; return 0; }
        if (m > 0xFFFFFFFFull) { *fl |= FF_NV; return sat; }
    } else {
        if (m > (a.sign ? 0x80000000ull : 0x7FFFFFFFull)) { *fl |= FF_NV; return sat; }
    }
    if (ix) *fl |= FF_NX;
    return a.sign ? (uint32_t)(0u - (uint32_t)m) : (uint32_t)m;
}

static uint64_t g_from_i32(uint32_t v, bool uns, const Fmt *f, uint32_t rm, uint32_t *fl) {
    if (!v) return 0;
    int sign = !uns && (v & 0x80000000u);
    uint64_t mag = sign ? (uint64_t)(0u - v) : v;
    int pos = 63 - clz64(mag);
    return round_pack(sign, pos, mag << (62 - pos), f, rm, fl);
}

/* From one format to the other: f32 to f64 is exact. */
static uint64_t g_convert(uint64_t A, const Fmt *from, const Fmt *to, uint32_t rm, uint32_t *fl) {
    Unp a = unpack(A, from);
    if (is_nan(&a)) {
        if (a.cls == C_SNAN) *fl |= FF_NV;
        return to->qnan;
    }
    if (a.cls == C_INF)  return pack_inf(a.sign, to);
    if (a.cls == C_ZERO) return pack_zero(a.sign, to);
    return round_pack(a.sign, a.exp, a.sig, to, rm, fl);
}

/* ---- The public wrappers ------------------------------------------- */

uint32_t sf32_add(uint32_t a, uint32_t b, uint32_t rm, uint32_t *fl) { return (uint32_t)g_add(a, b, &k_f32, rm, fl); }
uint32_t sf32_mul(uint32_t a, uint32_t b, uint32_t rm, uint32_t *fl) { return (uint32_t)g_mul(a, b, &k_f32, rm, fl); }
uint32_t sf32_div(uint32_t a, uint32_t b, uint32_t rm, uint32_t *fl) { return (uint32_t)g_div(a, b, &k_f32, rm, fl); }
uint32_t sf32_sqrt(uint32_t a, uint32_t rm, uint32_t *fl) { return (uint32_t)g_sqrt(a, &k_f32, rm, fl); }
uint32_t sf32_fma(uint32_t a, uint32_t b, uint32_t c, uint32_t rm, uint32_t *fl) { return (uint32_t)g_fma(a, b, c, &k_f32, rm, fl); }
uint64_t sf64_add(uint64_t a, uint64_t b, uint32_t rm, uint32_t *fl) { return g_add(a, b, &k_f64, rm, fl); }
uint64_t sf64_mul(uint64_t a, uint64_t b, uint32_t rm, uint32_t *fl) { return g_mul(a, b, &k_f64, rm, fl); }
uint64_t sf64_div(uint64_t a, uint64_t b, uint32_t rm, uint32_t *fl) { return g_div(a, b, &k_f64, rm, fl); }
uint64_t sf64_sqrt(uint64_t a, uint32_t rm, uint32_t *fl) { return g_sqrt(a, &k_f64, rm, fl); }
uint64_t sf64_fma(uint64_t a, uint64_t b, uint64_t c, uint32_t rm, uint32_t *fl) { return g_fma(a, b, c, &k_f64, rm, fl); }
uint64_t sf32_to_f64(uint32_t a, uint32_t *fl) { return g_convert(a, &k_f32, &k_f64, RM_RNE, fl); }
uint32_t sf64_to_f32(uint64_t a, uint32_t rm, uint32_t *fl) { return (uint32_t)g_convert(a, &k_f64, &k_f32, rm, fl); }
uint32_t sf32_to_i32(uint32_t a, bool u, uint32_t rm, uint32_t *fl) { return g_to_i32(a, &k_f32, u, rm, fl); }
uint32_t sf64_to_i32(uint64_t a, bool u, uint32_t rm, uint32_t *fl) { return g_to_i32(a, &k_f64, u, rm, fl); }
uint32_t sf32_from_i32(uint32_t v, bool u, uint32_t rm, uint32_t *fl) { return (uint32_t)g_from_i32(v, u, &k_f32, rm, fl); }
uint64_t sf64_from_i32(uint32_t v, bool u, uint32_t rm, uint32_t *fl) { return g_from_i32(v, u, &k_f64, rm, fl); }

/* ============================================================
 *  Sign injection, min/max, compares, classify: bit operations
 * ============================================================ */

/* An ordering key: unsigned order of keys is the numeric order of
 * non-NaN values, with -0 below +0. */
static inline uint64_t order_key(uint64_t v, const Fmt *f) {
    uint64_t s = sign_bit(1, f), all = s | (s - 1);
    return (v & s) ? (~v & all) : (v | s);
}

static uint64_t g_minmax(uint64_t A, uint64_t B, bool max, const Fmt *f, uint32_t *fl) {
    Unp a = unpack(A, f), b = unpack(B, f);
    if (a.cls == C_SNAN || b.cls == C_SNAN) *fl |= FF_NV;
    if (is_nan(&a) && is_nan(&b)) return f->qnan;
    if (is_nan(&a)) return B;
    if (is_nan(&b)) return A;
    bool a_less = order_key(A, f) < order_key(B, f);
    return (a_less != max) ? A : B;
}

/* 0 le, 1 lt, 2 eq */
static uint32_t g_compare(uint64_t A, uint64_t B, uint32_t which, const Fmt *f, uint32_t *fl) {
    Unp a = unpack(A, f), b = unpack(B, f);
    if (is_nan(&a) || is_nan(&b)) {
        if (which != 2 || a.cls == C_SNAN || b.cls == C_SNAN) *fl |= FF_NV;
        return 0;
    }
    if (a.cls == C_ZERO && b.cls == C_ZERO) return which != 1;
    uint64_t ka = order_key(A, f), kb = order_key(B, f);
    return which == 0 ? ka <= kb : which == 1 ? ka < kb : ka == kb;
}

static uint32_t g_classify(uint64_t A, const Fmt *f) {
    Unp a = unpack(A, f);
    uint32_t e = (uint32_t)(A >> f->m) & f->emax;
    switch (a.cls) {
    case C_INF:  return a.sign ? 1u << 0 : 1u << 7;
    case C_ZERO: return a.sign ? 1u << 3 : 1u << 4;
    case C_SNAN: return 1u << 8;
    case C_QNAN: return 1u << 9;
    default:
        if (e == 0) return a.sign ? 1u << 2 : 1u << 5;
        return a.sign ? 1u << 1 : 1u << 6;
    }
}

static uint64_t g_sgnj(uint64_t A, uint64_t B, uint32_t f3, const Fmt *f) {
    uint64_t s = sign_bit(1, f);
    uint64_t sb = f3 == 0 ? (B & s) : f3 == 1 ? (~B & s) : ((A ^ B) & s);
    return (A & ~s) | sb;
}

/* ============================================================
 *  OP-FP and the fused multiply-adds
 * ============================================================ */

static uint64_t sqrt_d(VmCpu *cpu, uint64_t a, uint32_t rm) {
#if VM_FPU_HOST_F64
    if (rm == RM_RNE) {
        double x, r;
        VM_FPU_PIN(a);
        memcpy(&x, &a, 8);
        r = VM_FPU_SQRT(x);
        uint64_t bits;
        memcpy(&bits, &r, 8);
        return (bits & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull ? F64_QNAN : bits;
    }
#endif
    return sf64_sqrt(a, rm, &cpu->fcsr);
}

static uint32_t sqrt_s(VmCpu *cpu, uint32_t a, uint32_t rm) {
#if VM_FPU_HOST_F32
    if (rm == RM_RNE) {
        float x, r;
        VM_FPU_PIN(a);
        memcpy(&x, &a, 4);
        r = VM_FPU_SQRTF(x);
        uint32_t bits;
        memcpy(&bits, &r, 4);
        return (bits & 0x7FFFFFFFu) > 0x7F800000u ? F32_QNAN : bits;
    }
#endif
    return sf32_sqrt(a, rm, &cpu->fcsr);
}

bool vm_fpu_execute(VmCpu *cpu, uint32_t insn, uint32_t insn_size) {
    uint32_t op  = insn & 0x7Fu;
    uint32_t rd  = (insn >> 7) & 0x1Fu;
    uint32_t f3  = (insn >> 12) & 0x7u;
    uint32_t rs1 = (insn >> 15) & 0x1Fu;
    uint32_t rs2 = (insn >> 20) & 0x1Fu;
    uint32_t f7  = insn >> 25;
    uint32_t fmt = f7 & 3u;                /* 0 single, 1 double */
    uint32_t rm  = f3 == RM_DYN ? VM_FRM(cpu) : f3;
    uint64_t *f  = cpu->fregs;
    uint32_t *x  = cpu->regs;
    uint32_t *fl = &cpu->fcsr;

    if (fmt > 1) goto illegal;

    if (op == 0x43 || op == 0x47 || op == 0x4B || op == 0x4F) {
        /* FMADD a*b+c, FMSUB a*b-c, FNMSUB -(a*b)+c, FNMADD -(a*b)-c */
        uint32_t rs3 = insn >> 27;
        bool neg_prod = op == 0x4B || op == 0x4F, neg_add = op == 0x47 || op == 0x4F;
        if (rm > RM_RMM) goto illegal;
        if (fmt == 0) {
            uint32_t s = 0x80000000u;
            f[rd] = fpu_box(fpu_fma_s(cpu, fpu_unbox(f[rs1]) ^ (neg_prod ? s : 0u), fpu_unbox(f[rs2]),
                                      fpu_unbox(f[rs3]) ^ (neg_add ? s : 0u), rm));
        } else {
            uint64_t s = 0x8000000000000000ull;
            f[rd] = fpu_fma_d(cpu, f[rs1] ^ (neg_prod ? s : 0u), f[rs2], f[rs3] ^ (neg_add ? s : 0u), rm);
        }
        cpu->flops_retired += 2;
        cpu->pc += insn_size;
        return true;
    }
    if (op != 0x53) goto illegal;

    const Fmt *F = fmt ? &k_f64 : &k_f32;
    uint64_t a = fmt ? f[rs1] : fpu_unbox(f[rs1]);
    uint64_t b = fmt ? f[rs2] : fpu_unbox(f[rs2]);
#define PUT(v) (f[rd] = fmt ? (uint64_t)(v) : fpu_box((uint32_t)(v)))

    switch (f7 >> 2) {
    case 0x00: case 0x01: case 0x02: case 0x03: {     /* FADD FSUB FMUL FDIV */
        if (rm > RM_RMM) goto illegal;
        int fop = (int)(f7 >> 2);
        PUT(fmt ? fpu_op_d(cpu, fop, a, b, rm) : fpu_op_s(cpu, fop, (uint32_t)a, (uint32_t)b, rm));
        cpu->flops_retired++;
        break;
    }
    case 0x0B:                                         /* FSQRT */
        if (rs2 != 0 || rm > RM_RMM) goto illegal;
        PUT(fmt ? sqrt_d(cpu, a, rm) : sqrt_s(cpu, (uint32_t)a, rm));
        cpu->flops_retired++;
        break;
    case 0x04:                                         /* FSGNJ FSGNJN FSGNJX */
        if (f3 > 2) goto illegal;
        PUT(g_sgnj(a, b, f3, F));
        break;
    case 0x05:                                         /* FMIN FMAX */
        if (f3 > 1) goto illegal;
        PUT(g_minmax(a, b, f3 == 1, F, fl));
        break;
    case 0x08:                                         /* FCVT.S.D, FCVT.D.S */
        if (rm > RM_RMM) goto illegal;
        if (fmt == 0 && rs2 == 1)      f[rd] = fpu_box(sf64_to_f32(f[rs1], rm, fl));
        else if (fmt == 1 && rs2 == 0) f[rd] = sf32_to_f64(fpu_unbox(f[rs1]), fl);
        else goto illegal;
        break;
    case 0x14:                                         /* FLE FLT FEQ */
        if (f3 > 2) goto illegal;
        x[rd] = g_compare(a, b, f3, F, fl);
        break;
    case 0x18:                                         /* FCVT.W, FCVT.WU */
        if (rs2 > 1 || rm > RM_RMM) goto illegal;
        x[rd] = g_to_i32(a, F, rs2 == 1, rm, fl);
        break;
    case 0x1A:                                         /* FCVT.S.W[U], FCVT.D.W[U] */
        if (rs2 > 1 || rm > RM_RMM) goto illegal;
        PUT(g_from_i32(x[rs1], rs2 == 1, F, rm, fl));
        break;
    case 0x1C:                                         /* FMV.X.W, FCLASS */
        if (rs2 != 0) goto illegal;
        if (f3 == 1)                 x[rd] = g_classify(a, F);
        else if (f3 == 0 && !fmt)    x[rd] = (uint32_t)f[rs1];   /* the raw low half, boxed or not */
        else goto illegal;
        break;
    case 0x1E:                                         /* FMV.W.X */
        if (rs2 != 0 || f3 != 0 || fmt) goto illegal;
        f[rd] = fpu_box(x[rs1]);
        break;
    default:
        goto illegal;
    }
#undef PUT
    cpu->pc += insn_size;
    return true;

illegal:
    cpu->trap_cause = TRAP_ILLEGAL_INSTR;
    cpu->trap_pc    = cpu->pc;
    cpu->trap_insn  = insn;
    return false;
}
