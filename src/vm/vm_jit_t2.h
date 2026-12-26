/* ============================================================
 *  vm_jit_t2.h — internal: the block translator for Thumb-2
 *  (vm_jit_t2.c), as the interpreter's block cache uses it.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef VM_JIT_T2_H
#define VM_JIT_T2_H

#include <stdint.h>
#include "vm_decode.h"
#include "vm/vm_jit.h"

#ifndef VM_JIT
#  define VM_JIT 0
#endif

/* A region as the translated code reads it: one entry for each of the
 * four regions an address's top two bits pick (SHARED's empty). */
typedef struct {
    const uint8_t *base;
    uint32_t       len;                  /* a load must end within it */
    uint32_t       wlen;                 /* a store must: 0 if read-only */
    uint32_t       pad;
} VmJitRegion;

/* What the translated code reads and counts: the regions, and the
 * instructions it may still retire (each block takes its own count off
 * as it starts, and stops, untouched, if that would go below 0). */
typedef struct {
    VmJitRegion r[4];
    int32_t     left;
    uint32_t    flops;                   /* floating-point operations done, for VmCpu's flops_retired */
} VmJitCtx;

/* A translated block, and any it chains to: x, the guest's registers
 * (VmCpu's regs, 33 of them). Returns the next PC in the low half, and
 * in the high half what to do there:
 *   VM_JIT_NEXT   look it up and go on (or a link's address, below)
 *   VM_JIT_STEP   run that one instruction in the interpreter: an access
 *                 the translated checks turned down (it may fault)
 *   VM_JIT_STOP   an instruction it doesn't translate: look it up
 * An exit to a known PC returns the address of its exit instead (even,
 * 0x100 and up): vm_jit_link points it straight at that PC's block. */
typedef uint64_t (*VmJitBlockFn)(uint32_t *x, VmJitCtx *ctx);
enum { VM_JIT_NEXT = 0, VM_JIT_STEP = 1, VM_JIT_STOP = 3 };

/* The most code one block can need: room for it, or vm_jit_translate
 * says no. */
#define VM_JIT_BLOCK_MAX 5120u

uint32_t     vm_jit_room(void);          /* 0 without a buffer */
void         vm_jit_reset(void);         /* forget every translation */
uint32_t     vm_jit_epoch(void);         /* changes at each reset */
VmJitBlockFn vm_jit_translate(const Decoded *ops, uint32_t n, uint32_t pc);
/* Points the exit at `exit` (a VM_JIT_NEXT link) at `to`, its PC's block. */
void         vm_jit_link(uint32_t exit, VmJitBlockFn to);

#endif /* VM_JIT_T2_H */
