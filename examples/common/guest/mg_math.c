/* ============================================================
 *  mg_math.c — see include/math.h. The guest's math library.
 *
 *  exp, log, sin, cos and atan follow fdlibm: its argument
 *  reductions, its kernels (sin and cos in the shorter form musl
 *  gives them, still fdlibm's), and its minimax polynomials'
 *  coefficients. Everything else is plain.
 *
 *  fdlibm's notice, for the parts that follow it:
 *
 *    Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
 *
 *    Developed at SunPro, a Sun Microsystems, Inc. business.
 *    Permission to use, copy, modify, and distribute this
 *    software is freely granted, provided that this notice
 *    is preserved.
 *
 *  The rest is public domain (CC0). No warranty.
 * ============================================================ */
#include <math.h>
#include <stdint.h>

#if defined(__riscv) && !defined(__riscv_flen)
#  error "mg_math.c is for hard-float guests: build with -march=rv32imfdc -mabi=ilp32d"
#endif

/* Every step here is rounded where the code says: no a*b+c contracted
 * into one fused multiply-add, which would change the bits. */
#pragma STDC FP_CONTRACT OFF

typedef union { double d; uint64_t u; } DU;
static inline uint64_t bits_of(double x) { DU v; v.d = x; return v.u; }
static inline double   from_bits(uint64_t u) { DU v; v.u = u; return v.d; }
static inline uint32_t high_of(double x) { return (uint32_t)(bits_of(x) >> 32); }
static inline double   with_high(double x, uint32_t hi) {
    return from_bits(((uint64_t)hi << 32) | (uint32_t)bits_of(x));
}

/* ---- Exact operations ---------------------------------------------- */

double sqrt(double x) {
#if defined(__riscv)
    double r;
    __asm__("fsqrt.d %0, %1" : "=f"(r) : "f"(x));
    return r;
#else
    return __builtin_sqrt(x);
#endif
}

float sqrtf(float x) {
#if defined(__riscv)
    float r;
    __asm__("fsqrt.s %0, %1" : "=f"(r) : "f"(x));
    return r;
#else
    return __builtin_sqrtf(x);
#endif
}

double fabs(double x) { return from_bits(bits_of(x) & 0x7FFFFFFFFFFFFFFFull); }
float  fabsf(float x) { return (float)fabs((double)x); }

double trunc(double x) {
    uint64_t u = bits_of(x);
    int e = (int)((u >> 52) & 0x7FF) - 1023;
    if (e >= 52) return x;                          /* an integer already, or inf or NaN */
    if (e < 0) return from_bits(u & 0x8000000000000000ull);
    return from_bits(u & ~(0x000FFFFFFFFFFFFFull >> e));
}

double floor(double x) { double t = trunc(x); return t > x ? t - 1.0 : t; }
double ceil(double x)  { double t = trunc(x); return t < x ? t + 1.0 : t; }
float  floorf(float x) { return (float)floor((double)x); }
float  ceilf(float x)  { return (float)ceil((double)x); }

double round(double x) {
    double t = trunc(x);
    if (fabs(x - t) >= 0.5) t += x < 0 ? -1.0 : 1.0;
    return t;
}

double modf(double x, double *ip) {
    double t = trunc(x);
    *ip = t;
    if (isinf(x)) return from_bits(bits_of(x) & 0x8000000000000000ull);
    return from_bits((bits_of(x - t) & 0x7FFFFFFFFFFFFFFFull) | (bits_of(x) & 0x8000000000000000ull));
}

double scalbn(double x, int n) {
    double y = x;
    if (n > 1023) {
        y *= 0x1p1023;
        n -= 1023;
        if (n > 1023) { y *= 0x1p1023; n -= 1023; if (n > 1023) n = 1023; }
    } else if (n < -1022) {
        y *= 0x1p-1022 * 0x1p53;                    /* keep bits until the last step */
        n += 1022 - 53;
        if (n < -1022) { y *= 0x1p-1022 * 0x1p53; n += 1022 - 53; if (n < -1022) n = -1022; }
    }
    return y * from_bits((uint64_t)(0x3FF + n) << 52);
}

double ldexp(double x, int n) { return scalbn(x, n); }

/* fmod, exact: subtract from |x| the largest y * 2^k not over it, until
 * it's under |y|. Each subtraction is exact (Sterbenz: y * 2^k is
 * between half of |x| and |x|), so the remainder is too. */
double fmod(double x, double y) {
    if (isnan(x) || isnan(y) || isinf(x) || y == 0.0) return (x * y) / (x * y);
    double ax = fabs(x), ay = fabs(y);
    if (ax < ay) return x;
    int ex, ey;
    ex = (int)(bits_of(ax) >> 52) - 1023;
    ey = (int)(bits_of(ay) >> 52) - 1023;
    while (ax >= ay) {
        int k = ex - ey;
        double t = scalbn(ay, k);
        if (t > ax) t = scalbn(ay, --k);
        ax -= t;
        if (ax == 0.0) break;
        ex = (int)(bits_of(ax) >> 52) - 1023;
    }
    return from_bits(bits_of(ax) | (bits_of(x) & 0x8000000000000000ull));
}

/* ---- exp (fdlibm e_exp.c) ------------------------------------------ */

static const double
    ln2_hi  = 6.93147180369123816490e-01,
    ln2_lo  = 1.90821492927058770002e-10,
    inv_ln2 = 1.44269504088896338700e+00,
    P1 =  1.66666666666666019037e-01,
    P2 = -2.77777777770155933842e-03,
    P3 =  6.61375632143793436117e-05,
    P4 = -1.65339022054652515390e-06,
    P5 =  4.13813679705723846039e-08;

double exp(double x) {
    if (isnan(x)) return x + x;
    if (x > 7.09782712893383973096e+02) return 0x1p1023 * 0x1p1023;       /* overflow */
    if (x < -7.45133219101941108420e+02) return 0x1p-1022 * 0x1p-1022;    /* underflow */
    double hi, lo, ax = fabs(x);
    int k;
    if (ax > 0.5 * 6.93147180559945286227e-01) {
        k = (int)(inv_ln2 * x + (x < 0 ? -0.5 : 0.5));
        hi = x - k * ln2_hi;                        /* exact for |k| < 2^11 */
        lo = k * ln2_lo;
    } else if (ax < 0x1p-28) {
        return 1.0 + x;
    } else {
        k = 0;
        hi = x;
        lo = 0;
    }
    double r = hi - lo, t = r * r;
    double c = r - t * (P1 + t * (P2 + t * (P3 + t * (P4 + t * P5))));
    if (k == 0) return 1.0 - ((r * c) / (c - 2.0) - r);
    double y = 1.0 - ((lo - (r * c) / (2.0 - c)) - hi);
    return scalbn(y, k);
}

float expf(float x) { return (float)exp((double)x); }

/* ---- log (fdlibm e_log.c) ------------------------------------------ */

static const double
    Lg1 = 6.666666666666735130e-01,
    Lg2 = 3.999999999940941908e-01,
    Lg3 = 2.857142874366239149e-01,
    Lg4 = 2.222219843214978396e-01,
    Lg5 = 1.818357216161805012e-01,
    Lg6 = 1.531383769920937332e-01,
    Lg7 = 1.479819860511658591e-01;

double log(double x) {
    uint64_t u = bits_of(x);
    int32_t hx = (int32_t)(u >> 32);
    uint32_t lx = (uint32_t)u;
    int k = 0;
    if (hx < 0x00100000) {                          /* x < 2^-1022: subnormal, zero or negative */
        if (((hx & 0x7FFFFFFF) | lx) == 0) return -1.0 / 0.0;
        if (hx < 0) return (x - x) / 0.0;
        k -= 54;
        x *= 0x1p54;
        hx = (int32_t)high_of(x);
    }
    if (hx >= 0x7FF00000) return x + x;
    k += (hx >> 20) - 1023;
    hx &= 0x000FFFFF;
    int32_t i = (hx + 0x95F64) & 0x100000;          /* x into [sqrt(2)/2, sqrt(2)) */
    x = with_high(x, (uint32_t)(hx | (i ^ 0x3FF00000)));
    k += i >> 20;
    double f = x - 1.0, dk = (double)k;
    if ((0x000FFFFF & (2 + hx)) < 3) {              /* |f| < 2^-20 */
        if (f == 0.0) return k == 0 ? 0.0 : dk * ln2_hi + dk * ln2_lo;
        double R = f * f * (0.5 - 0.33333333333333333 * f);
        return k == 0 ? f - R : dk * ln2_hi - ((R - dk * ln2_lo) - f);
    }
    double s = f / (2.0 + f), z = s * s, w = z * z;
    int32_t j = 0x6B851 - hx;
    i = hx - 0x6147A;
    double t1 = w * (Lg2 + w * (Lg4 + w * Lg6));
    double t2 = z * (Lg1 + w * (Lg3 + w * (Lg5 + w * Lg7)));
    double R = t2 + t1;
    if ((i | j) > 0) {
        double hfsq = 0.5 * f * f;
        return k == 0 ? f - (hfsq - s * (hfsq + R))
                      : dk * ln2_hi - ((hfsq - (s * (hfsq + R) + dk * ln2_lo)) - f);
    }
    return k == 0 ? f - s * (f - R) : dk * ln2_hi - ((s * (f - R) - dk * ln2_lo) - f);
}

float  logf(float x) { return (float)log((double)x); }
double log10(double x) { return log(x) * 4.34294481903251816668e-01; }

/* ---- pow: exact for small integer powers, else exp(y log x) --------
 * log's ulp of error is multiplied by y log x: 100 ulps near 1e38. */

double pow(double x, double y) {
    if (y == 0.0) return 1.0;
    if (isnan(x) || isnan(y)) return x + y;
    double yi = trunc(y);
    if (yi == y && fabs(y) <= 64.0) {
        int n = (int)fabs(y);
        double r = 1.0, b = x;
        while (n) { if (n & 1) r *= b; b *= b; n >>= 1; }
        return y < 0 ? 1.0 / r : r;
    }
    if (x < 0) {
        if (yi != y) return (x - x) / (x - x);      /* NaN */
        double r = exp(y * log(-x));
        return fmod(y, 2.0) != 0.0 ? -r : r;
    }
    if (x == 0.0) return y > 0 ? 0.0 : 1.0 / 0.0;
    return exp(y * log(x));
}

float powf(float x, float y) { return (float)pow((double)x, (double)y); }

/* ---- sin, cos, tan ------------------------------------------------- */

static const double
    S1 = -1.66666666666666324348e-01,
    S2 =  8.33333333332248946124e-03,
    S3 = -1.98412698298579493134e-04,
    S4 =  2.75573137070700676789e-06,
    S5 = -2.50507602534068634195e-08,
    S6 =  1.58969099521155010221e-10,
    C1 =  4.16666666666666019037e-02,
    C2 = -1.38888888888741095749e-03,
    C3 =  2.48015872894767294178e-05,
    C4 = -2.75573143513906633035e-07,
    C5 =  2.08757232129817482790e-09,
    C6 = -1.13596475577881948265e-11;

/* sin and cos on [-pi/4, pi/4] of x + y, y a tail below x's ulp. */
static double k_sin(double x, double y, int iy) {
    double z = x * x, w = z * z;
    double r = S2 + z * (S3 + z * S4) + z * w * (S5 + z * S6);
    double v = z * x;
    if (iy == 0) return x + v * (S1 + z * r);
    return x - ((z * (0.5 * y - v * r) - y) - v * S1);
}

static double k_cos(double x, double y) {
    double z = x * x, w = z * z;
    double r = z * (C1 + z * (C2 + z * C3)) + w * w * (C4 + z * (C5 + z * C6));
    double hz = 0.5 * z;
    w = 1.0 - hz;
    return w + (((1.0 - w) - hz) + (z * r - x * y));
}

static const double
    inv_pio2 = 6.36619772367581382433e-01,
    pio2_1   = 1.57079632673412561417e+00,      /* the first 33 bits of pi/2 */
    pio2_1t  = 6.07710050650619224932e-11,      /* pi/2 - pio2_1 */
    pio2_2   = 6.07710050630396597660e-11,
    pio2_2t  = 2.02226624879595063154e-21,
    pio2_3   = 2.02226624871116645580e-21,
    pio2_3t  = 8.47842766036889956997e-32;

/* x - n * pi/2 into y[0] + y[1]; returns n. fdlibm's medium case,
 * good to about 2^20 * pi/2 and then slowly worse. */
static int rem_pio2(double x, double *y) {
    double fn = x * inv_pio2 + 0x1.8p52 - 0x1.8p52;   /* round to an integer */
    int n = (int)fn;
    double r = x - fn * pio2_1, w = fn * pio2_1t;
    y[0] = r - w;
    int ex = (int)(high_of(x) >> 20 & 0x7FF), ey = (int)(high_of(y[0]) >> 20 & 0x7FF);
    if (ex - ey > 16) {                              /* cancelled: another 33 bits of pi/2 */
        double t = r;
        w = fn * pio2_2;
        r = t - w;
        w = fn * pio2_2t - ((t - r) - w);
        y[0] = r - w;
        ey = (int)(high_of(y[0]) >> 20 & 0x7FF);
        if (ex - ey > 49) {                          /* and another */
            t = r;
            w = fn * pio2_3;
            r = t - w;
            w = fn * pio2_3t - ((t - r) - w);
            y[0] = r - w;
        }
    }
    y[1] = (r - y[0]) - w;
    return n;
}

double sin(double x) {
    double ax = fabs(x), y[2];
    if (ax <= 7.85398163397448278999e-01) {          /* pi/4 */
        if (ax < 0x1p-26) return x;
        return k_sin(x, 0.0, 0);
    }
    if (!isfinite(x)) return x - x;
    switch (rem_pio2(x, y) & 3) {
    case 0:  return  k_sin(y[0], y[1], 1);
    case 1:  return  k_cos(y[0], y[1]);
    case 2:  return -k_sin(y[0], y[1], 1);
    default: return -k_cos(y[0], y[1]);
    }
}

double cos(double x) {
    double ax = fabs(x), y[2];
    if (ax <= 7.85398163397448278999e-01) {
        if (ax < 0x1p-27) return 1.0;
        return k_cos(x, 0.0);
    }
    if (!isfinite(x)) return x - x;
    switch (rem_pio2(x, y) & 3) {
    case 0:  return  k_cos(y[0], y[1]);
    case 1:  return -k_sin(y[0], y[1], 1);
    case 2:  return -k_cos(y[0], y[1]);
    default: return  k_sin(y[0], y[1], 1);
    }
}

double tan(double x) { return sin(x) / cos(x); }
float  sinf(float x) { return (float)sin((double)x); }
float  cosf(float x) { return (float)cos((double)x); }

/* ---- atan (fdlibm s_atan.c), atan2 --------------------------------- */

static const double atan_hi[] = {
    4.63647609000806093515e-01, 7.85398163397448278999e-01,
    9.82793723247329054082e-01, 1.57079632679489655800e+00,
};
static const double atan_lo[] = {
    2.26987774529616870924e-17, 3.06161699786838301793e-17,
    1.39033110312309984516e-17, 6.12323399573676603587e-17,
};
static const double aT[] = {
     3.33333333333329318027e-01, -1.99999999998764832476e-01,
     1.42857142725034663711e-01, -1.11111104054623557880e-01,
     9.09088713343650656196e-02, -7.69187620504482999495e-02,
     6.66107313738753120669e-02, -5.83357013379057348645e-02,
     4.97687799461593236017e-02, -3.65315727442169155270e-02,
     1.62858201153657823623e-02,
};

double atan(double x) {
    uint32_t ix = high_of(x) & 0x7FFFFFFF;
    int neg = signbit(x), id;
    if (ix >= 0x44100000) {                          /* |x| >= 2^66 */
        if (isnan(x)) return x + x;
        return neg ? -atan_hi[3] - atan_lo[3] : atan_hi[3] + atan_lo[3];
    }
    if (ix < 0x3FDC0000) {                           /* |x| < 0.4375 */
        if (ix < 0x3E200000) return x;               /* |x| < 2^-29 */
        id = -1;
    } else {
        x = fabs(x);
        if (ix < 0x3FF30000) {                       /* |x| < 1.1875 */
            if (ix < 0x3FE60000) { id = 0; x = (2.0 * x - 1.0) / (2.0 + x); }
            else                 { id = 1; x = (x - 1.0) / (x + 1.0); }
        } else if (ix < 0x40038000) {                /* |x| < 2.4375 */
            id = 2; x = (x - 1.5) / (1.0 + 1.5 * x);
        } else {
            id = 3; x = -1.0 / x;
        }
    }
    double z = x * x, w = z * z;
    double s1 = z * (aT[0] + w * (aT[2] + w * (aT[4] + w * (aT[6] + w * (aT[8] + w * aT[10])))));
    double s2 = w * (aT[1] + w * (aT[3] + w * (aT[5] + w * (aT[7] + w * aT[9]))));
    if (id < 0) return x - x * (s1 + s2);
    z = atan_hi[id] - ((x * (s1 + s2) - atan_lo[id]) - x);
    return neg ? -z : z;
}

float atanf(float x) { return (float)atan((double)x); }

double atan2(double y, double x) {
    if (isnan(x) || isnan(y)) return x + y;
    double pi = 3.14159265358979311600e+00;
    if (x == 0.0) {
        if (y == 0.0) return signbit(x) ? (signbit(y) ? -pi : pi) : y;
        return y > 0 ? pi / 2 : -pi / 2;
    }
    if (isinf(x)) {
        if (isinf(y)) return (x > 0 ? pi / 4 : 3 * pi / 4) * (y > 0 ? 1 : -1);
        return x > 0 ? (signbit(y) ? -0.0 : 0.0) : (signbit(y) ? -pi : pi);
    }
    double a = atan(fabs(y / x));
    if (x < 0) a = pi - a;
    return signbit(y) ? -a : a;
}
