/* bench/linpack.c — the LINPACK benchmark: solve A x = b, A a random
 * n x n matrix, by LU decomposition with partial pivoting (LINPACK's
 * DGEFA and DGESL, column by column with DAXPY, as Dongarra's 1979
 * benchmark does), and count 2/3 n^3 + 2 n^2 floating-point operations
 * a solve.
 *
 * Built twice by apps.hxproj: linpack.elf in double precision, and
 * linpacks.elf (LINPACK_SINGLE) in single. n is 32: the classic
 * n = 100 needs 80 KB, and a VM's data is 16 KB on the Nucleo board.
 * At n = 32 the loops are short, so MFLOPS here is lower than a big
 * n would give.
 *
 * It prints the MFLOPS by the formula and as the VM counted them, the
 * normalized residual (|Ax - b| / (n |A| |x| eps): small means the
 * solve is right), and a hash of x's bits, which should be the same
 * on every host: the VM's arithmetic is IEEE 754 everywhere.
 *
 * Written for Microgarbage OS from LINPACK's algorithms (public
 * domain). Public domain (CC0). No warranty. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "bench.h"

#ifdef LINPACK_SINGLE
typedef float REAL;
#  define PREC "single"
#  define TAG  "linpacks"
#  define EPS  1.1920928955078125e-07       /* 2^-23 */
#else
typedef double REAL;
#  define PREC "double"
#  define TAG  "linpack"
#  define EPS  2.220446049250313e-16        /* 2^-52 */
#endif

enum { N = 32, LDA = N };
#define RUN_MS 2000.0

static REAL a[LDA * N], b[N], x[N];
static int  ipvt[N];

static REAL absr(REAL v) { return v < 0 ? -v : v; }

/* LINPACK's test matrix: entries in [-2, 2) from a linear congruential
 * generator, and b the row sums, so x is all ones. Returns max |a|. */
static REAL matgen(void) {
    int init = 1325;
    REAL norma = 0;
    for (int j = 0; j < N; j++)
        for (int i = 0; i < N; i++) {
            init = 3125 * init % 65536;
            a[LDA * j + i] = (REAL)((init - 32768.0) / 16384.0);
            if (absr(a[LDA * j + i]) > norma) norma = absr(a[LDA * j + i]);
        }
    for (int i = 0; i < N; i++) b[i] = 0;
    for (int j = 0; j < N; j++)
        for (int i = 0; i < N; i++) b[i] += a[LDA * j + i];
    return norma;
}

/* dy += da * dx */
static void daxpy(int n, REAL da, const REAL *dx, REAL *dy) {
    if (n <= 0 || da == 0) return;
    for (int i = 0; i < n; i++) dy[i] += da * dx[i];
}

static void dscal(int n, REAL da, REAL *dx) {
    for (int i = 0; i < n; i++) dx[i] *= da;
}

static int idamax(int n, const REAL *dx) {
    int best = 0;
    REAL dmax = absr(dx[0]);
    for (int i = 1; i < n; i++)
        if (absr(dx[i]) > dmax) { best = i; dmax = absr(dx[i]); }
    return best;
}

/* LU factorization with partial pivoting, in place. */
static int dgefa(void) {
    int info = 0;
    for (int k = 0; k < N - 1; k++) {
        REAL *col = &a[LDA * k];
        int l = idamax(N - k, &col[k]) + k;
        ipvt[k] = l;
        if (col[l] == 0) { info = k + 1; continue; }
        if (l != k) { REAL t = col[l]; col[l] = col[k]; col[k] = t; }
        dscal(N - (k + 1), -1 / col[k], &col[k + 1]);
        for (int j = k + 1; j < N; j++) {
            REAL *cj = &a[LDA * j];
            REAL t = cj[l];
            if (l != k) { cj[l] = cj[k]; cj[k] = t; }
            daxpy(N - (k + 1), t, &col[k + 1], &cj[k + 1]);
        }
    }
    ipvt[N - 1] = N - 1;
    if (a[LDA * (N - 1) + N - 1] == 0) info = N;
    return info;
}

/* Solves with the factors: b becomes x. */
static void dgesl(void) {
    for (int k = 0; k < N - 1; k++) {
        int l = ipvt[k];
        REAL t = b[l];
        if (l != k) { b[l] = b[k]; b[k] = t; }
        daxpy(N - (k + 1), t, &a[LDA * k + k + 1], &b[k + 1]);
    }
    for (int kb = 0; kb < N; kb++) {
        int k = N - (kb + 1);
        b[k] /= a[LDA * k + k];
        daxpy(k, -b[k], &a[LDA * k], &b[0]);
    }
}

int main(void) {
    const double ops = (2.0 * N * N * N) / 3.0 + 2.0 * N * N;
    printf(TAG ": LINPACK, n=%u, %s precision\n", (unsigned)N, PREC);

    /* The timed loop: matgen, dgefa and dgesl; then matgen alone, to
     * take its time back out, as the original benchmark does. */
    uint32_t solves = 0;
    uint64_t flops = 0;
    double t0 = bench_ms(), t;
    do {
        matgen();
        uint64_t f0 = bench_flops();
        if (dgefa()) { printf(TAG ": the matrix is singular\n"); return 1; }
        dgesl();
        flops += bench_flops() - f0;
        solves++;
        t = bench_ms() - t0;
    } while (t < RUN_MS);
    memcpy(x, b, sizeof x);                 /* the last solve's x, before matgen's timing overwrites b */
    double t1 = bench_ms();
    for (uint32_t i = 0; i < solves; i++) matgen();
    double tgen = bench_ms() - t1;
    double ms = t - tgen;
    if (ms <= 0) ms = 1;

    printf(TAG ": %u solves in ", (unsigned)solves);
    bench_print3(ms / 1000.0);
    printf(" s (matgen's ");
    bench_print3(tgen / 1000.0);
    printf(" s taken out)\n" TAG ": ");
    bench_print3(ops * solves / ms / 1000.0);
#ifdef BENCH_NATIVE
    (void)flops;
    printf(" MFLOPS by 2/3 n^3 + 2 n^2\n");
#else
    printf(" MFLOPS by 2/3 n^3 + 2 n^2; the VM counted ");
    bench_print3(u64_to_double(flops) / ms / 1000.0);
    printf("\n");
#endif

    /* Check the last solve: x should be all ones. */
    REAL norma = matgen();
    for (int i = 0; i < N; i++) b[i] = -b[i];
    for (int j = 0; j < N; j++)                       /* b = A x - b */
        for (int i = 0; i < N; i++) b[i] += a[LDA * j + i] * x[j];
    REAL resid = 0, normx = 0;
    uint32_t h = BENCH_HASH_INIT;
    for (int i = 0; i < N; i++) {
        if (absr(b[i]) > resid) resid = absr(b[i]);
        if (absr(x[i]) > normx) normx = absr(x[i]);
        uint64_t bits = 0;
        memcpy(&bits, &x[i], sizeof x[i]);
        h = bench_hash(h, (uint32_t)bits);
        h = bench_hash(h, (uint32_t)(bits >> 32));
    }
    double residn = (double)resid / (N * (double)norma * (double)normx * EPS);
    printf(TAG ": normalized residual ");
    bench_print3(residn);
    printf(", x hash %08x: %s\n", (unsigned)h, residn < 100.0 ? "ok" : "WRONG");
    return residn < 100.0 ? 0 : 1;
}
