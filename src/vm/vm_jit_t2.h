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
    uint32_t       fast;                 /* wlen less 8, or 0: the inline check's limit */
} VmJitRegion;

/* Where an indirect jump (JALR) finds its target's translation: a
 * guest PC and its block's code (Thumb bit set), at
 * (pc >> 1) & 255. Cleared whenever the translations or the VM's code
 * change; the interpreter fills it. */
typedef struct {
    uint32_t  pc;
    uintptr_t code;
} VmJitTarget;
#define VM_JIT_TARGETS 256u

/* What the translated code reads and counts: the regions, and the
 * instructions it may still retire (the code keeps that in a register
 * while it runs, each block taking its own count off as it starts, and
 * stores it back as it returns; a block it wouldn't fit returns first). */
typedef struct {
    VmJitRegion  r[4];
    int32_t      left;
    uint32_t     flops;                  /* floating-point operations done, for VmCpu's flops_retired */
    uint32_t     host[6];                /* r4-r9 at a stop, for vm_jit_stopped */
} VmJitCtx;

/* A translated block's code: run it, and any it chains to, with
 * vm_jit_run (x, the guest's registers: VmCpu's regs, 33 of them). That
 * returns the next PC in the low half, and in the high half what to do
 * there:
 *   VM_JIT_NEXT   look it up and go on (or a link's address, below)
 *   VM_JIT_STEP   run that one instruction in the interpreter: an access
 *                 the translated checks turned down (it may fault)
 *   VM_JIT_STOP   an instruction it doesn't translate: look it up
 * An exit to a known PC returns the address of its exit instead (even,
 * 0x100 and up): vm_jit_link points it straight at that PC's block. */
typedef const struct VmJitCode *VmJitBlockFn;
enum { VM_JIT_NEXT = 0, VM_JIT_STEP = 1, VM_JIT_STOP = 3, VM_JIT_JUMP = 5 };
/* VM_JIT_JUMP: an indirect jump its table didn't know: look it up, and
 * put it in the table (vm_jit_target). */

uint64_t     vm_jit_run(VmJitBlockFn block, uint32_t *x, VmJitCtx *ctx);
/* The rest of a stop (what: VM_JIT_STEP) or of running out of time
 * (VM_JIT_NEXT), for vm_jit_run: lr, the return address of the BL that
 * came back, finds its description. The guest registers the block had in
 * the M7's into x, the count and flops not done taken back in ctx; the
 * PC to go on at. */
uint32_t     vm_jit_stopped(uintptr_t lr, uint32_t what, uint32_t *x, VmJitCtx *ctx);
uint32_t     vm_jit_room(void);          /* left in the current chunk; 0 without a buffer */
int          vm_jit_enabled(void);       /* a buffer, so translations */
void         vm_jit_reset(void);         /* forget every translation */
uint32_t     vm_jit_epoch(void);         /* changes at each reset */
/* The translation of n operations, or NULL: *full says if only because
 * what's left of the current chunk is too little (vm_jit_next_chunk, and
 * again). They're a path through the code, pcs[k] the PC of ops[k]: past
 * a branch it goes on at whichever side pcs[k + 1] is, and past a JAL or
 * a JALR at its target (known, for a JALR: a return to a call before it).
 * One that ends with a branch or JAL to pcs[0] is a loop. All within 64 KB
 * of pcs[0]. */
#define VM_JIT_MAX 64u                   /* operations a translation, at most */
VmJitBlockFn vm_jit_translate(const Decoded *ops, const uint32_t *pcs, uint32_t n, int *full);
/* Whether it translates an operation, and the integer register that one
 * writes (0: none): what the interpreter chooses the path by. */
int          vm_jit_translatable(const Decoded *d);
uint32_t     vm_jit_writes(const Decoded *d);
/* The oldest chunk's translations forgotten, and the next blocks put
 * there: the blocks whose code was in *lo .. *hi must forget it too. */
void         vm_jit_next_chunk(uintptr_t *lo, uintptr_t *hi);
/* Points the exit at `exit` (a VM_JIT_NEXT link) at `to`, its PC's block. */
void         vm_jit_link(uint32_t exit, VmJitBlockFn to);
/* The indirect jumps' table; an entry for pc; all of it forgotten (as
 * vm_jit_reset does too, and the interpreter when another VM's code runs) */
VmJitTarget *vm_jit_targets(void);
void         vm_jit_target(uint32_t pc, VmJitBlockFn to);
void         vm_jit_targets_clear(void);

#endif /* VM_JIT_T2_H */
