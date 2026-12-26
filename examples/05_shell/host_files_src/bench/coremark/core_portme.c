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

/* CoreMark's port to a Microgarbage OS guest (core_portme.h): the
 * timer is the VM's tick counter, at the rate SYS_TICK_HZ gives. */
#include "coremark.h"
#include "core_portme.h"
#ifndef BENCH_NATIVE
#  include "vm_runtime.h"
#endif

#if VALIDATION_RUN
volatile ee_s32 seed1_volatile = 0x3415;
volatile ee_s32 seed2_volatile = 0x3415;
volatile ee_s32 seed3_volatile = 0x66;
#endif
#if PERFORMANCE_RUN
volatile ee_s32 seed1_volatile = 0x0;
volatile ee_s32 seed2_volatile = 0x0;
volatile ee_s32 seed3_volatile = 0x66;
#endif
#if PROFILE_RUN
volatile ee_s32 seed1_volatile = 0x8;
volatile ee_s32 seed2_volatile = 0x8;
volatile ee_s32 seed3_volatile = 0x8;
#endif
volatile ee_s32 seed4_volatile = ITERATIONS;
volatile ee_s32 seed5_volatile = 0;

static CORETIMETYPE start_time_val, stop_time_val;

#ifdef BENCH_NATIVE
/* Natively (the Nucleo-H745ZI-Q's bench command): the board's milliseconds. */
uint32_t host_platform_monotonic_ms(void *userdata);
void start_time(void) { start_time_val = host_platform_monotonic_ms(NULL); }
void stop_time(void)  { stop_time_val = host_platform_monotonic_ms(NULL); }
static ee_u32 tick_hz(void) { return 1000u; }
#else
void start_time(void) { start_time_val = _vm_sys0(SYS_TICKS_NOW); }
void stop_time(void)  { stop_time_val = _vm_sys0(SYS_TICKS_NOW); }
static ee_u32 tick_hz(void) { return _vm_sys0(SYS_TICK_HZ); }
#endif

CORE_TICKS get_time(void) { return (CORE_TICKS)(stop_time_val - start_time_val); }

secs_ret time_in_secs(CORE_TICKS ticks) {
    ee_u32 hz = tick_hz();
    return (secs_ret)ticks / (secs_ret)(hz ? hz : 1000u);
}

ee_u32 default_num_contexts = 1;

void portable_init(core_portable *p, int *argc, char *argv[]) {
    (void)argc;
    (void)argv;
    if (sizeof(ee_ptr_int) < sizeof(ee_u8 *))
        ee_printf("ERROR! Please define ee_ptr_int to a type that holds a pointer!\n");
    if (sizeof(ee_u32) != 4)
        ee_printf("ERROR! Please define ee_u32 to a 32b unsigned type!\n");
    ee_printf("coremark: CoreMark (EEMBC), about 10 s: CoreMark/s at the end\n");
    p->portable_id = 1;
}

void portable_fini(core_portable *p) { p->portable_id = 0; }
