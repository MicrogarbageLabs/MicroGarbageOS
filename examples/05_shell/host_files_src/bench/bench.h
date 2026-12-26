/* bench/bench.h — what the benchmarks share: the time, the VM's
 * counters, and printing a number with decimals (the guest's printf
 * has no %f, and no 64-bit division without a runtime library).
 *
 * BENCH_NATIVE builds them for a microcontroller itself, not a VM (the
 * Nucleo-H745ZI-Q's bench command, boards/nucleo-h745/bench/): the time
 * from the board's millisecond count, and no VM counters (0).
 *
 * The counters are RISC-V CSRs the VM keeps: instret, the guest
 * instructions retired, and hpmcounter3, the floating-point operations
 * (an add, multiply, divide or square root counts 1, a fused
 * multiply-add 2), so a benchmark can report what it really did.
 *
 * Public domain (CC0). No warranty. */
#ifndef BENCH_H
#define BENCH_H

#include <stdint.h>
#include <stdio.h>

#ifdef BENCH_NATIVE

uint32_t host_platform_monotonic_ms(void *userdata);   /* vm/host_platform.h: the board's */

static inline double bench_ms(void) { return (double)host_platform_monotonic_ms((void *)0); }
static inline uint64_t bench_instret(void) { return 0; }
static inline uint64_t bench_flops(void)   { return 0; }

#else

#include "vm_runtime.h"

/* Milliseconds, as a double: ticks at the VM's tick rate. */
static inline double bench_ms(void) {
    static double ms_per_tick;
    if (ms_per_tick == 0.0) {
        uint32_t hz = _vm_sys0(SYS_TICK_HZ);
        ms_per_tick = 1000.0 / (double)(hz ? hz : 1000u);
    }
    return (double)_vm_sys0(SYS_TICKS_NOW) * ms_per_tick;
}

#define BENCH_CSR64(lo, hi)                                                   \
    ({ uint32_t h_, l_, h2_;                                                  \
       do {                                                                   \
           __asm__ volatile("csrr %0, " #hi : "=r"(h_));                      \
           __asm__ volatile("csrr %0, " #lo : "=r"(l_));                      \
           __asm__ volatile("csrr %0, " #hi : "=r"(h2_));                     \
       } while (h_ != h2_);                                                   \
       ((uint64_t)h_ << 32) | l_; })

static inline uint64_t bench_instret(void) { return BENCH_CSR64(0xC02, 0xC82); }
static inline uint64_t bench_flops(void)   { return BENCH_CSR64(0xC03, 0xC83); }

#endif /* BENCH_NATIVE */

static inline double u64_to_double(uint64_t v) {
    return (double)(uint32_t)(v >> 32) * 4294967296.0 + (double)(uint32_t)v;
}


/* v with 3 decimals, rounded: "12.345" */
static inline void bench_print3(double v) {
    if (v < 0) { putchar('-'); v = -v; }
    if (v >= 4294967.0) { printf("%u", (unsigned)(v >= 4294967295.0 ? 4294967295u : (uint32_t)v)); return; }
    uint32_t m = (uint32_t)(v * 1000.0 + 0.5);
    printf("%u.%03u", m / 1000u, m % 1000u);
}

/* FNV-1a over 32-bit words: a result's bits, to compare hosts. */
static inline uint32_t bench_hash(uint32_t h, uint32_t w) {
    for (int i = 0; i < 4; i++) { h ^= (w >> (8 * i)) & 0xFFu; h *= 16777619u; }
    return h;
}
#define BENCH_HASH_INIT 2166136261u

#endif
