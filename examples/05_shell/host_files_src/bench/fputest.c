/* bench/fputest.c — the VM's F and D extensions, the same everywhere.
 *
 * Runs each floating-point instruction (arithmetic, fused
 * multiply-add, square root, sign injection, min/max, compares,
 * classify and conversions, single and double), in each of the five
 * rounding modes where it has one, on special values and pseudo-random
 * operands, and hashes every result's bits and the fflags it raised.
 * The VM computes round to nearest even on the host's own FPU (SSE on
 * a PC, the Cortex-M7's FPU on the board) and the other modes in
 * software, so the same hash on every host means the same bits and
 * flags from every host's FPU. FPUTEST_EXPECT is the hash of a run on
 * Linux, checked against the VM's unit tests (src/vm/tests).
 *
 * Public domain (CC0). No warranty. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "bench.h"

#define FPUTEST_EXPECT 0xcc41f685u    /* the hash on Linux (x86-64, SSE) */
enum { ROUNDS = 3000 };

static uint32_t g_hash = BENCH_HASH_INIT, g_ops;
static uint64_t g_rng = 0x9E3779B97F4A7C15ull;

static uint64_t rnd64(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

static const uint32_t k_s[] = {
    0x00000000, 0x80000000, 0x00000001, 0x80000001, 0x007FFFFF, 0x00800000, 0x80800000,
    0x3F800000, 0xBF800000, 0x3F800001, 0x3F7FFFFF, 0x40000000, 0x3F000000, 0x7F7FFFFF,
    0xFF7FFFFF, 0x7F800000, 0xFF800000, 0x7FC00000, 0xFFC00001, 0x7F800001, 0x4B800000,
    0x33800000, 0x4F000000, 0xCF000000, 0x4F800000, 0x40200000, 0xC0200000,
};
static const uint64_t k_d[] = {
    0x0000000000000000ull, 0x8000000000000000ull, 0x0000000000000001ull, 0x000FFFFFFFFFFFFFull,
    0x0010000000000000ull, 0x3FF0000000000000ull, 0xBFF0000000000000ull, 0x3FF0000000000001ull,
    0x3FEFFFFFFFFFFFFFull, 0x4000000000000000ull, 0x7FEFFFFFFFFFFFFFull, 0x7FF0000000000000ull,
    0xFFF0000000000000ull, 0x7FF8000000000000ull, 0x7FF0000000000001ull, 0x41E0000000000000ull,
    0xC1E0000000000000ull, 0x41EFFFFFFFE00000ull, 0x3CA0000000000000ull, 0x380FFFFFF0000000ull,
    0x36A0000000000000ull, 0x4004000000000000ull,
};
#define NS (sizeof k_s / sizeof k_s[0])
#define ND (sizeof k_d / sizeof k_d[0])

static uint32_t pick_s(uint32_t near) {
    switch (rnd64() % 4) {
    case 0:  return k_s[rnd64() % NS];
    case 1:  return (uint32_t)rnd64();
    case 2:  return (near & 0xFF800000u) ^ ((uint32_t)rnd64() & 0x807FFFFFu) ^ ((uint32_t)(rnd64() % 3) << 23);
    default: return ((uint32_t)rnd64() & 0x807FFFFFu) | ((uint32_t)(rnd64() % 6) << 23)
                    | ((rnd64() & 1) ? 0x7C000000u : 0);
    }
}
static uint64_t pick_d(uint64_t near) {
    switch (rnd64() % 4) {
    case 0:  return k_d[rnd64() % ND];
    case 1:  return rnd64();
    case 2:  return (near & 0xFFF0000000000000ull) ^ (rnd64() & 0x800FFFFFFFFFFFFFull) ^ ((rnd64() % 3) << 52);
    default: return (rnd64() & 0x800FFFFFFFFFFFFFull) | ((rnd64() % 6) << 52)
                    | ((rnd64() & 1) ? 0x7FA0000000000000ull : 0);
    }
}

static inline void flags_clear(void) { __asm__ volatile("csrw fflags, x0"); }
static inline uint32_t flags_get(void) { uint32_t f; __asm__ volatile("csrr %0, fflags" : "=r"(f)); return f; }

static void take(uint32_t bits) { g_hash = bench_hash(bench_hash(g_hash, bits), flags_get()); g_ops++; }
static void take_s(float r)  { uint32_t b; memcpy(&b, &r, 4); take(b); }
static void take_d(double r) { uint64_t b; memcpy(&b, &r, 8); take((uint32_t)b); take((uint32_t)(b >> 32)); g_ops--; }

/* One instruction in each rounding mode: rne rtz rdn rup rmm. */
#define RM5(STMT)                                                     \
    do {                                                              \
        flags_clear(); STMT(rne);                                     \
        flags_clear(); STMT(rtz);                                     \
        flags_clear(); STMT(rdn);                                     \
        flags_clear(); STMT(rup);                                     \
        flags_clear(); STMT(rmm);                                     \
    } while (0)

#define S2(OP, rm) { float r; __asm__ volatile(OP " %0, %1, %2, " #rm : "=f"(r) : "f"(fa), "f"(fb)); take_s(r); }
#define D2(OP, rm) { double r; __asm__ volatile(OP " %0, %1, %2, " #rm : "=f"(r) : "f"(da), "f"(db)); take_d(r); }
#define S3(OP, rm) { float r; __asm__ volatile(OP " %0, %1, %2, %3, " #rm : "=f"(r) : "f"(fa), "f"(fb), "f"(fc)); take_s(r); }
#define D3(OP, rm) { double r; __asm__ volatile(OP " %0, %1, %2, %3, " #rm : "=f"(r) : "f"(da), "f"(db), "f"(dc)); take_d(r); }

#define S_ADD(rm)  S2("fadd.s", rm)
#define S_SUB(rm)  S2("fsub.s", rm)
#define S_MUL(rm)  S2("fmul.s", rm)
#define S_DIV(rm)  S2("fdiv.s", rm)
#define D_ADD(rm)  D2("fadd.d", rm)
#define D_SUB(rm)  D2("fsub.d", rm)
#define D_MUL(rm)  D2("fmul.d", rm)
#define D_DIV(rm)  D2("fdiv.d", rm)
#define S_MADD(rm)  S3("fmadd.s", rm)
#define S_MSUB(rm)  S3("fmsub.s", rm)
#define S_NMSUB(rm) S3("fnmsub.s", rm)
#define S_NMADD(rm) S3("fnmadd.s", rm)
#define D_MADD(rm)  D3("fmadd.d", rm)
#define D_MSUB(rm)  D3("fmsub.d", rm)
#define D_NMSUB(rm) D3("fnmsub.d", rm)
#define D_NMADD(rm) D3("fnmadd.d", rm)
#define S_SQRT(rm) { float r; __asm__ volatile("fsqrt.s %0, %1, " #rm : "=f"(r) : "f"(fa)); take_s(r); }
#define D_SQRT(rm) { double r; __asm__ volatile("fsqrt.d %0, %1, " #rm : "=f"(r) : "f"(da)); take_d(r); }
#define S_CVTW(rm)  { int32_t r; __asm__ volatile("fcvt.w.s %0, %1, " #rm : "=r"(r) : "f"(fa)); take((uint32_t)r); }
#define S_CVTWU(rm) { uint32_t r; __asm__ volatile("fcvt.wu.s %0, %1, " #rm : "=r"(r) : "f"(fa)); take(r); }
#define D_CVTW(rm)  { int32_t r; __asm__ volatile("fcvt.w.d %0, %1, " #rm : "=r"(r) : "f"(da)); take((uint32_t)r); }
#define D_CVTWU(rm) { uint32_t r; __asm__ volatile("fcvt.wu.d %0, %1, " #rm : "=r"(r) : "f"(da)); take(r); }
#define S_FROMW(rm)  { float r; __asm__ volatile("fcvt.s.w %0, %1, " #rm : "=f"(r) : "r"(iv)); take_s(r); }
#define S_FROMWU(rm) { float r; __asm__ volatile("fcvt.s.wu %0, %1, " #rm : "=f"(r) : "r"(iv)); take_s(r); }
#define S_FROMD(rm)  { float r; __asm__ volatile("fcvt.s.d %0, %1, " #rm : "=f"(r) : "f"(da)); take_s(r); }

#define PLAIN(T, OP, a, b, take_fn)                                                   \
    { T r; flags_clear(); __asm__ volatile(OP " %0, %1, %2" : "=f"(r) : "f"(a), "f"(b)); take_fn(r); }
#define TOINT2(OP, a, b)                                                              \
    { uint32_t r; flags_clear(); __asm__ volatile(OP " %0, %1, %2" : "=r"(r) : "f"(a), "f"(b)); take(r); }

static void one_round(void) {
    uint32_t sa = pick_s(0x3F800000u), sb = pick_s(sa), sc = pick_s(rnd64() & 1 ? sa : sb);
    uint64_t xa = pick_d(0x3FF0000000000000ull), xb = pick_d(xa), xc = pick_d(rnd64() & 1 ? xa : xb);
    float fa, fb, fc;
    double da, db, dc;
    memcpy(&fa, &sa, 4); memcpy(&fb, &sb, 4); memcpy(&fc, &sc, 4);
    memcpy(&da, &xa, 8); memcpy(&db, &xb, 8); memcpy(&dc, &xc, 8);
    int32_t iv = (int32_t)((uint32_t)rnd64() >> (rnd64() % 32));
    if (rnd64() & 1) iv = -iv;

    RM5(S_ADD); RM5(S_SUB); RM5(S_MUL); RM5(S_DIV); RM5(S_SQRT);
    RM5(D_ADD); RM5(D_SUB); RM5(D_MUL); RM5(D_DIV); RM5(D_SQRT);
    RM5(S_MADD); RM5(S_MSUB); RM5(S_NMSUB); RM5(S_NMADD);
    RM5(D_MADD); RM5(D_MSUB); RM5(D_NMSUB); RM5(D_NMADD);
    RM5(S_CVTW); RM5(S_CVTWU); RM5(D_CVTW); RM5(D_CVTWU);
    RM5(S_FROMW); RM5(S_FROMWU); RM5(S_FROMD);

    { double r; flags_clear(); __asm__ volatile("fcvt.d.s %0, %1" : "=f"(r) : "f"(fa)); take_d(r); }
    { double r; flags_clear(); __asm__ volatile("fcvt.d.w %0, %1" : "=f"(r) : "r"(iv)); take_d(r); }
    { double r; flags_clear(); __asm__ volatile("fcvt.d.wu %0, %1" : "=f"(r) : "r"(iv)); take_d(r); }
    PLAIN(float, "fmin.s", fa, fb, take_s);   PLAIN(float, "fmax.s", fa, fb, take_s);
    PLAIN(double, "fmin.d", da, db, take_d);  PLAIN(double, "fmax.d", da, db, take_d);
    PLAIN(float, "fsgnj.s", fa, fb, take_s);  PLAIN(float, "fsgnjn.s", fa, fb, take_s);
    PLAIN(float, "fsgnjx.s", fa, fb, take_s); PLAIN(double, "fsgnjx.d", da, db, take_d);
    TOINT2("feq.s", fa, fb); TOINT2("flt.s", fa, fb); TOINT2("fle.s", fa, fb);
    TOINT2("feq.d", da, db); TOINT2("flt.d", da, db); TOINT2("fle.d", da, db);
    { uint32_t r; flags_clear(); __asm__ volatile("fclass.s %0, %1" : "=r"(r) : "f"(fa)); take(r); }
    { uint32_t r; flags_clear(); __asm__ volatile("fclass.d %0, %1" : "=r"(r) : "f"(da)); take(r); }
    /* A double's register read as a single: not NaN-boxed, so NaN. */
    PLAIN(float, "fadd.s", da, fb, take_s);
}

int main(void) {
    printf("fputest: the F and D extensions, every rounding mode\n");
    double t0 = bench_ms();
    for (int i = 0; i < ROUNDS; i++) one_round();
    double ms = bench_ms() - t0;
    printf("fputest: %u results in ", (unsigned)g_ops);
    bench_print3(ms / 1000.0);
    printf(" s, hash %08x", (unsigned)g_hash);
    if (FPUTEST_EXPECT == 0) { printf("\n"); return 0; }
    printf(": %s\n", g_hash == FPUTEST_EXPECT ? "the same as on Linux" : "DIFFERENT from Linux");
    return g_hash == FPUTEST_EXPECT ? 0 : 1;
}
