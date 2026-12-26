/*
Copyright 2018 Embedded Microprocessor Benchmark Consortium (EEMBC)

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.

Original Author: Shay Gal-on
*/

/* CoreMark's port to a Microgarbage OS guest: a RISC-V VM, rv32imfdc
 * hard-float, timed by the VM's ticks (SYS_TICKS_NOW), its output
 * through the VM's standard output (uart_send_char in ee_printf.c).
 * Adapted from CoreMark's barebones port; the benchmark's own files
 * are unchanged. */
#ifndef CORE_PORTME_H
#define CORE_PORTME_H

#define HAS_FLOAT  1     /* for the time in seconds and CoreMark/s, with the VM's D extension */
#define HAS_TIME_H 0
#define USE_CLOCK  0
#define HAS_STDIO  0
#define HAS_PRINTF 0

#ifndef COMPILER_VERSION
#  ifdef __clang__
#    define COMPILER_VERSION "clang " __clang_version__
#  else
#    define COMPILER_VERSION "GCC" __VERSION__
#  endif
#endif
#ifndef COMPILER_FLAGS
#  ifdef BENCH_NATIVE
#    define COMPILER_FLAGS "-O2 -mcpu=cortex-m7 -mfpu=fpv5-d16 (native, no VM)"
#  else
#    define COMPILER_FLAGS "-O2 -march=rv32imfdc -mabi=ilp32d (a Microgarbage OS VM)"
#  endif
#endif
#define MEM_LOCATION "STATIC"

#include <stddef.h>
#include <stdint.h>
typedef signed short   ee_s16;
typedef unsigned short ee_u16;
typedef int32_t        ee_s32;
typedef float          ee_f32;
typedef unsigned char  ee_u8;
typedef uint32_t       ee_u32;
typedef ee_u32         ee_ptr_int;
typedef size_t         ee_size_t;
#ifndef NULL
#  define NULL ((void *)0)
#endif

#define align_mem(x) (void *)(4 + (((ee_ptr_int)(x)-1) & ~3))

#define CORETIMETYPE ee_u32
typedef ee_u32 CORE_TICKS;

#define SEED_METHOD     SEED_VOLATILE
#define MEM_METHOD      MEM_STATIC
#define MULTITHREAD     1
#define USE_PTHREAD     0
#define USE_FORK        0
#define USE_SOCKET      0
#define MAIN_HAS_NOARGC 1
#define MAIN_HAS_NORETURN 0

/* 0: CoreMark picks the count itself, enough for its 10 seconds. */
#ifndef ITERATIONS
#  define ITERATIONS 0
#endif

extern ee_u32 default_num_contexts;

typedef struct CORE_PORTABLE_S {
    ee_u8 portable_id;
} core_portable;

void portable_init(core_portable *p, int *argc, char *argv[]);
void portable_fini(core_portable *p);

#if !defined(PROFILE_RUN) && !defined(PERFORMANCE_RUN) && !defined(VALIDATION_RUN)
#  if (TOTAL_DATA_SIZE == 1200)
#    define PROFILE_RUN 1
#  elif (TOTAL_DATA_SIZE == 2000)
#    define PERFORMANCE_RUN 1
#  else
#    define VALIDATION_RUN 1
#  endif
#endif

int ee_printf(const char *fmt, ...);

#endif /* CORE_PORTME_H */
