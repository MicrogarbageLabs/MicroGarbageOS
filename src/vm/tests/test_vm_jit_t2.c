/* Tests for the translator's code buffer (src/vm/vm_jit_t2.c): its four
 * chunks, evicting the oldest (the exits elsewhere linked into it put
 * back, the jump table's entries into it forgotten), and a block too big
 * for what's left of a chunk writing nothing past it. The code itself is
 * Thumb-2, run only on the board; this is the bookkeeping around it, which
 * is C. The translator keeps code addresses in 32 bits (the M7's), so the
 * buffer must be below 4 GB: on Linux x86-64, mmap's MAP_32BIT. Elsewhere
 * these skip.
 * Public domain (CC0). No warranty. */

#if defined(__linux__) && defined(__x86_64__)
#  define _GNU_SOURCE
#  include <sys/mman.h>
#  define JIT_TESTABLE 1
#else
#  define JIT_TESTABLE 0
#endif

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "vm_jit_t2"
#include "hxtests.h"
#include "../vm_jit_t2.h"

#include <stdint.h>
#include <string.h>

enum { BUF = 8192, GUARD = 64 };

static uint8_t *buffer(void) {
#if JIT_TESTABLE
    static uint8_t *b;
    if (!b) {
        void *p = mmap(NULL, BUF + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
        b = p == MAP_FAILED ? NULL : p;
    }
    return b;
#else
    return NULL;
#endif
}

#define OP(o, d_, s1, s2, i) { .op = o, .rd = d_, .rs1 = s1, .rs2 = s2, .imm = i, .len = 4 }

/* A block's linkable exit to pc: a BL, and pc in the word after it */
static uint16_t *find_exit(VmJitBlockFn f, uint32_t pc) {
    uint16_t *h = (uint16_t *)((uintptr_t)f & ~(uintptr_t)1);
    for (int i = 0; i < 256; i++)
        if ((h[i] & 0xF800u) == 0xF000u && (h[i + 1] & 0xD000u) == 0xD000u &&
            h[i + 2] == (pc & 0xFFFFu) && h[i + 3] == (pc >> 16)) return &h[i];
    return NULL;
}

static uint8_t *setup(void) {
    uint8_t *b = buffer();
    if (!b) { hxtests_skip("needs a buffer below 4 GB (Linux x86-64)"); return NULL; }
    vm_jit_set_code_buffer(b, BUF);
    return b;
}

HXTEST(evicting_a_chunk_puts_back_the_exits_linked_into_it) {
    if (!setup()) return;
    const Decoded blk[] = { OP(DOP_ADDI, 10, 10, 0, 1), OP(DOP_JAL, 32, 0, 0, -4) };
    int full;
    uintptr_t lo, hi;
    VmJitBlockFn a = vm_jit_translate(blk, 2, 0x100, &full);         /* chunk 0 */
    HXREQUIRE(a != NULL);
    vm_jit_next_chunk(&lo, &hi);                                      /* chunk 1 */
    VmJitBlockFn b = vm_jit_translate(blk, 2, 0x200, &full);
    HXREQUIRE(b != NULL);
    uint16_t *exit = find_exit(b, 0x200);                             /* its JAL's, back to 0x200 */
    HXREQUIRE(exit != NULL);
    const uint16_t o0 = exit[0], o1 = exit[1];
    vm_jit_link((uint32_t)(uintptr_t)exit, a);
    HXREQUIRE(exit[0] != o0 || exit[1] != o1);                        /* a B.W now */
    vm_jit_target(0x100, a);
    HXREQUIRE_EQ_INT(0x100, (int)vm_jit_targets()[(0x100 >> 1) & 255].pc);

    vm_jit_next_chunk(&lo, &hi);                                      /* 2, 3: a stays */
    vm_jit_next_chunk(&lo, &hi);
    HXREQUIRE(exit[0] != o0 || exit[1] != o1);
    vm_jit_next_chunk(&lo, &hi);                                      /* 0: a goes */
    HXREQUIRE((uintptr_t)a >= lo && (uintptr_t)a < hi);
    HXREQUIRE_EQ_INT(o0, exit[0]);                                    /* b's exit as it was */
    HXREQUIRE_EQ_INT(o1, exit[1]);
    HXREQUIRE_EQ_INT(1, (int)vm_jit_targets()[(0x100 >> 1) & 255].pc);   /* the table's entry gone */
}

HXTEST(a_full_chunk_says_so_and_writes_nothing_past_the_buffer) {
    uint8_t *buf = setup();
    if (!buf) return;
    Decoded big[32];                                  /* loads and stores: their general paths make it long */
    for (int i = 0; i < 31; i++) {
        Decoded t = OP((i & 1) ? DOP_SW : DOP_LW, 5 + (i % 8), 2, 6, 4 * i);
        big[i] = t;
    }
    Decoded br = OP(DOP_BNE, 0, 5, 6, -64);
    big[31] = br;
    uint32_t *guard = (uint32_t *)(buf + BUF);
    for (int g = 0; g < GUARD / 4; g++) guard[g] = 0xDEADBEEFu;
    int full = 0, made = 0;
    uintptr_t lo, hi;
    for (int lap = 0; lap < 12; lap++) {              /* round the chunks three times, each filled */
        for (int n = 1; n <= 32; n++) {               /* every length, so the last one ends anywhere */
            VmJitBlockFn f = vm_jit_translate(big + 32 - n, (uint32_t)n, 0x400, &full);
            if (f) made++;
            else HXREQUIRE(full);
        }
        vm_jit_next_chunk(&lo, &hi);
    }
    HXREQUIRE(made > 12);
    for (int g = 0; g < GUARD / 4; g++) HXREQUIRE_EQ_INT((int)0xDEADBEEFu, (int)guard[g]);
}

HXTEST(a_reset_forgets_the_links_and_the_table) {
    if (!setup()) return;
    const Decoded blk[] = { OP(DOP_ADDI, 10, 10, 0, 1), OP(DOP_JAL, 32, 0, 0, -4) };
    int full;
    VmJitBlockFn a = vm_jit_translate(blk, 2, 0x100, &full);
    HXREQUIRE(a != NULL);
    vm_jit_target(0x100, a);
    uint32_t epoch = vm_jit_epoch();
    vm_jit_reset();
    HXREQUIRE(vm_jit_epoch() != epoch);
    HXREQUIRE_EQ_INT(1, (int)vm_jit_targets()[(0x100 >> 1) & 255].pc);
}

/* The last BL of a block's code, which ends at the next one's start (or
 * a halfword before, for its alignment): the return address it leaves */
static uintptr_t last_bl(VmJitBlockFn next) {
    const uint16_t *h = (const uint16_t *)((uintptr_t)next & ~(uintptr_t)1) - 2;
    if (!((h[0] & 0xF800u) == 0xF000u && (h[1] & 0xD000u) == 0xD000u)) h--;
    return (uintptr_t)(h + 2) | 1u;
}

HXTEST(a_stop_puts_back_the_registers_the_count_and_the_flops) {
    if (!setup()) return;
    /* x10 and x11, used twice, live in host registers; the multiply can
     * stop (a subnormal), after x10 is written and before x11 is */
    const Decoded blk[] = {
        OP(DOP_ADDI, 10, 10, 0, 1), OP(DOP_FADD_D, 1, 2, 3, 0), OP(DOP_ADDI, 10, 10, 0, 1),
        OP(DOP_FMUL_D, 4, 5, 6, 0), OP(DOP_ADDI, 11, 11, 0, 1), OP(DOP_FADD_D, 1, 2, 3, 0),
        OP(DOP_JAL, 32, 0, 0, 8),
    };
    int full;
    HXREQUIRE(vm_jit_translate(blk, 7, 0x12340, &full) != NULL);
    VmJitBlockFn next = vm_jit_translate(blk, 7, 0x300, &full);
    HXREQUIRE(next != NULL);
    uint32_t x[33];
    for (uint32_t i = 0; i < 33; i++) x[i] = 1000 + i;
    VmJitCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.left  = 50;
    ctx.flops = 3;                                    /* the block's, all counted as it started */
    for (uint32_t i = 0; i < 6; i++) ctx.host[i] = 77;
    HXREQUIRE_EQ_INT(0x1234C, (int)vm_jit_stopped(last_bl(next), VM_JIT_STEP, x, &ctx));
    HXREQUIRE_EQ_INT(54, ctx.left);                   /* the multiply and the three after it */
    HXREQUIRE_EQ_INT(1, (int)ctx.flops);              /* the first add's */
    for (int i = 0; i < 33; i++) HXREQUIRE_EQ_INT(i == 10 ? 77 : 1000 + i, (int)x[i]);
}

HXTEST(out_of_time_goes_on_at_the_blocks_start) {
    if (!setup()) return;
    const Decoded blk[] = { OP(DOP_ADDI, 10, 10, 0, 1), OP(DOP_JAL, 32, 0, 0, -4) };   /* no stops: it ends with that */
    int full;
    HXREQUIRE(vm_jit_translate(blk, 2, 0x12340, &full) != NULL);
    VmJitBlockFn next = vm_jit_translate(blk, 2, 0x300, &full);
    HXREQUIRE(next != NULL);
    uint32_t x[33] = { 0 };
    VmJitCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.left = 1;
    HXREQUIRE_EQ_INT(0x12340, (int)vm_jit_stopped(last_bl(next), VM_JIT_NEXT, x, &ctx));
    HXREQUIRE_EQ_INT(1, ctx.left);
}

HXTESTS_MAIN()
