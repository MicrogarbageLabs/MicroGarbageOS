/* ============================================================
 *  config.h — compile-time configuration for the garbage library
 *
 *  Selects build-wide options. Override any of these by defining
 *  them before including this header (e.g. -DGARBAGE_SCHED_MODE=...)
 *  or by editing this file for your target.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#ifndef GARBAGE_CONFIG_H
#define GARBAGE_CONFIG_H

/* ------------------------------------------------------------
 *  Scheduling discipline
 *
 *  The execution model is selected here (see docs/execution-model.md).
 *  Both configurations are multi-task; the axis is scheduling
 *  discipline, not task count.
 *
 *    GARBAGE_SCHED_COOPERATIVE — the existing vm_sched: one host
 *        thread, budgeted vm_step, tasks yield/block. No systick.
 *        Lower footprint. The accessible default and the safety net.
 *
 *    GARBAGE_SCHED_PREEMPTIVE  — thread-per-task, a systick preempts
 *        across a fixed-priority ready set. Real on the micro;
 *        simulated on Windows (timer thread + SuspendThread) and on
 *        POSIX (timer signal) for development.
 *
 *  The unused mode's code is stripped on the micro.
 * ------------------------------------------------------------ */
#define GARBAGE_SCHED_COOPERATIVE  0
#define GARBAGE_SCHED_PREEMPTIVE   1

#ifndef GARBAGE_SCHED_MODE
#define GARBAGE_SCHED_MODE  GARBAGE_SCHED_COOPERATIVE
#endif

/* ------------------------------------------------------------
 *  Hosted or bare metal
 *
 *  GARBAGE_HOSTED 1 (the default): the host runs under an OS, Linux
 *  or Windows, with terminals and directories. 0: bare metal (the
 *  STM32H745's cores, whose targets set it), where the console is a
 *  transport and the files are the host's own volumes (trashfs,
 *  hxFAT): no termios, no /host passthrough of a disk's directories.
 * ------------------------------------------------------------ */
#ifndef GARBAGE_HOSTED
#define GARBAGE_HOSTED  1
#endif

/* ------------------------------------------------------------
 *  The interpreter's block cache
 *
 *  VM_DECODE_CACHE_BITS: the log2 of how many decoded instructions it
 *  holds, 8 bytes each, in basic blocks (src/vm/vm_core.c), with a hash
 *  table of a quarter as many blocks (16 bytes each on a 32-bit host, 20
 *  with the translator, 24 on a 64-bit one): 12 or 13 bytes an
 *  instruction on a microcontroller. Shared by every VM. Under the cooperative scheduler, 10 by default without
 *  GARBAGE_HOSTED (1024 instructions, 12 KB) and 13 with it (8192, for
 *  a PC: enough for all of CoreMark's). A program whose busy code
 *  outgrows it has blocks decoded again, which costs little on a
 *  Cortex-M7 (CoreMark there: 49.6 at 10, 51.8 at 12) and more on a PC.
 *  7 to 16, or 0 to turn it off, as it always is under the preemptive
 *  one.
 *
 *  VM_FPU_FAST_PATH: the F and D extensions' common instructions
 *  (loads and stores, arithmetic, fused multiply-adds, sign
 *  injection, compares, moves, and conversions to and from 32-bit
 *  integers) decoded into the table too. 1 by default; 0 leaves them
 *  to the slower, general path (src/vm/vm_fpu.c), with the same
 *  results.
 * ------------------------------------------------------------ */

/* ------------------------------------------------------------
 *  Container default pool sizes
 *
 *  Aggregated here so one umbrella config carries the build-wide
 *  knobs, but the per-type node-count defaults live in their own
 *  file. Same override rule: define a knob before this header is
 *  reached (build -D or host pre-include) and its #ifndef leaves
 *  your value untouched.
 * ------------------------------------------------------------ */
#include "containers/containers_config.h"

/* ------------------------------------------------------------
 *  hxFAT: which FAT formats are compiled in (FAT12/16/32 on,
 *  exFAT off by default) and its memory budget. Same override
 *  rule as above.
 * ------------------------------------------------------------ */
#include "storage/hxfat_config.h"

#endif /* GARBAGE_CONFIG_H */
