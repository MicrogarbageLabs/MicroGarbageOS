/* ============================================================
 *  math.h — the guest's math library (mg_math.c)
 *
 *  For guests built hard-float (-march=rv32imfdc -mabi=ilp32d): the
 *  VM's F and D extensions do the arithmetic, and these functions are
 *  ordinary guest code, so they give the same bits on every host.
 *  Measured against glibc: exp, log, sin, cos, atan and atan2 within
 *  1 ulp, log10 2; sqrt, floor, ceil, trunc, round, modf and fmod
 *  exact. sin, cos and tan lose bits past |x| = 2^20 * pi/2, where
 *  their argument reduction runs out. pow multiplies out integer
 *  powers up to 64, and otherwise is exp(y * log x), whose error grows
 *  with the result: about 100 ulps near 1e38.
 *  Add ../../common/guest/mg_math.c to the project's sources.
 *
 *  Public domain (CC0), but for mg_math.c's fdlibm parts (Sun's notice).
 * ============================================================ */
#ifndef MICROGARBAGE_GUEST_MATH_H
#define MICROGARBAGE_GUEST_MATH_H

#ifdef __cplusplus
extern "C" {
#endif

#define HUGE_VAL  __builtin_huge_val()
#define HUGE_VALF __builtin_huge_valf()
#define INFINITY  __builtin_inff()
#define NAN       __builtin_nanf("")
#define M_PI      3.14159265358979323846
#define M_E       2.7182818284590452354

#define isnan(x)    __builtin_isnan(x)
#define isinf(x)    __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x)  __builtin_signbit(x)

double sqrt(double x);
double fabs(double x);
double floor(double x);
double ceil(double x);
double trunc(double x);
double round(double x);
double modf(double x, double *ip);
double fmod(double x, double y);
double ldexp(double x, int n);
double scalbn(double x, int n);
double exp(double x);
double log(double x);
double log10(double x);
double pow(double x, double y);
double sin(double x);
double cos(double x);
double tan(double x);
double atan(double x);
double atan2(double y, double x);

float sqrtf(float x);
float fabsf(float x);
float floorf(float x);
float ceilf(float x);
float expf(float x);
float logf(float x);
float powf(float x, float y);
float sinf(float x);
float cosf(float x);
float atanf(float x);

#ifdef __cplusplus
}
#endif

#endif
