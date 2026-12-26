/* bench/whetstone.c — the Whetstone benchmark (Curnow and Wichmann,
 * 1976), in double precision: its modules of array arithmetic,
 * procedure calls, branches, integer arithmetic, trigonometry and
 * standard functions, weighted so one pass with LOOP = 1 is 100,000
 * Whetstone instructions. The result is MWIPS, millions of Whetstone
 * instructions a second. Modules 7 and 11 call sin, cos, atan, exp,
 * log and sqrt, so it measures the guest's math library as well
 * (../../common/guest/mg_math.c).
 *
 * The loop counts and constants are the benchmark's own, as in its
 * widely used C translation. The hash of the final values should be
 * the same on every host.
 *
 * Written for Microgarbage OS from the published algorithm. Public
 * domain (CC0). No warranty. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "bench.h"

#define RUN_MS 2000.0

static double T, T1, T2, E1[5];
static int    J, K, L;

static void PA(double E[]) {
    for (int j = 0; j < 6; j++) {
        E[1] = (E[1] + E[2] + E[3] - E[4]) * T;
        E[2] = (E[1] + E[2] - E[3] + E[4]) * T;
        E[3] = (E[1] - E[2] + E[3] + E[4]) * T;
        E[4] = (-E[1] + E[2] + E[3] + E[4]) / T2;
    }
}

static void P0(void) {
    E1[J] = E1[K];
    E1[K] = E1[L];
    E1[L] = E1[J];
}

static void P3(double X, double Y, double *Z) {
    double X1 = X, Y1 = Y;
    X1 = T * (X1 + Y1);
    Y1 = T * (X1 + Y1);
    *Z = (X1 + Y1) / T2;
}

static double X, Y, Z;

/* One run of LOOP units of 100,000 Whetstone instructions. */
static void whetstone(int LOOP) {
    T = .499975;
    T1 = 0.50025;
    T2 = 2.0;
    int N2 = 12 * LOOP, N3 = 14 * LOOP, N4 = 345 * LOOP, N6 = 210 * LOOP;
    int N7 = 32 * LOOP, N8 = 899 * LOOP, N9 = 616 * LOOP, N11 = 93 * LOOP;

    /* Module 1 (simple identifiers) has a weight of 0. */

    /* Module 2: array elements */
    E1[1] = 1.0; E1[2] = -1.0; E1[3] = -1.0; E1[4] = -1.0;
    for (int i = 1; i <= N2; i++) {
        E1[1] = (E1[1] + E1[2] + E1[3] - E1[4]) * T;
        E1[2] = (E1[1] + E1[2] - E1[3] + E1[4]) * T;
        E1[3] = (E1[1] - E1[2] + E1[3] + E1[4]) * T;
        E1[4] = (-E1[1] + E1[2] + E1[3] + E1[4]) * T;
    }

    /* Module 3: an array as a parameter */
    for (int i = 1; i <= N3; i++) PA(E1);

    /* Module 4: conditional jumps */
    J = 1;
    for (int i = 1; i <= N4; i++) {
        J = J == 1 ? 2 : 3;
        J = J > 2 ? 0 : 1;
        J = J < 1 ? 1 : 0;
    }

    /* Module 5 has a weight of 0. Module 6: integer arithmetic */
    J = 1; K = 2; L = 3;
    for (int i = 1; i <= N6; i++) {
        J = J * (K - J) * (L - K);
        K = L * K - (L - J) * K;
        L = (L - K) * (K + J);
        E1[L - 1] = J + K + L;
        E1[K - 1] = J * K * L;
    }

    /* Module 7: trigonometric functions */
    X = Y = 0.5;
    for (int i = 1; i <= N7; i++) {
        X = T * atan(T2 * sin(X) * cos(X) / (cos(X + Y) + cos(X - Y) - 1.0));
        Y = T * atan(T2 * sin(Y) * cos(Y) / (cos(X + Y) + cos(X - Y) - 1.0));
    }

    /* Module 8: procedure calls */
    X = Y = Z = 1.0;
    for (int i = 1; i <= N8; i++) P3(X, Y, &Z);

    /* Module 9: array references */
    J = 1; K = 2; L = 3;
    E1[1] = 1.0; E1[2] = 2.0; E1[3] = 3.0;
    for (int i = 1; i <= N9; i++) P0();

    /* Module 10 has a weight of 0. Module 11: standard functions */
    X = 0.75;
    for (int i = 1; i <= N11; i++) X = sqrt(exp(log(X) / T1));
}

static uint32_t hash_double(uint32_t h, double v) {
    uint64_t b;
    memcpy(&b, &v, 8);
    return bench_hash(bench_hash(h, (uint32_t)b), (uint32_t)(b >> 32));
}

int main(void) {
    printf("whetstone: Whetstone, double precision\n");
    uint32_t loops = 0;
    uint64_t f0 = bench_flops(), i0 = bench_instret();
    double t0 = bench_ms(), ms;
    do {
        whetstone(1);
        loops++;
        ms = bench_ms() - t0;
    } while (ms < RUN_MS);
    uint64_t flops = bench_flops() - f0, insns = bench_instret() - i0;

    printf("whetstone: %u passes of 100,000 Whetstone instructions in ", (unsigned)loops);
    bench_print3(ms / 1000.0);
    printf(" s\nwhetstone: ");
    bench_print3(100.0 * loops / ms);
#ifdef BENCH_NATIVE
    (void)flops; (void)insns;
    printf(" MWIPS\n");
#else
    printf(" MWIPS; ");
    bench_print3(u64_to_double(flops) / ms / 1000.0);
    printf(" MFLOPS and ");
    bench_print3(u64_to_double(insns) / ms / 1000.0);
    printf(" million guest instructions a second\n");
#endif

    uint32_t h = BENCH_HASH_INIT;
    for (int i = 1; i <= 4; i++) h = hash_double(h, E1[i]);
    h = hash_double(hash_double(hash_double(h, X), Y), Z);
    h = bench_hash(bench_hash(bench_hash(h, (uint32_t)J), (uint32_t)K), (uint32_t)L);
    printf("whetstone: hash of the final values %08x\n", (unsigned)h);
    return 0;
}
