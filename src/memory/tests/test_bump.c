/* Tests for bump allocator (caller-provided-region path).
 *
 * The slab-backed path (bump_init_from_slab) is exercised when
 * slab_stack is built; for now we test the standalone path.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "bump"
#include "hxtests.h"
#include "memory/bump.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Working buffer for most tests. */
static uint8_t g_buf[4096];

/* ============================================================
 *  Init / lifecycle
 * ============================================================ */

HXTEST(init_basic) {
    BumpAllocator b;
    BumpResult r = bump_init(&b, g_buf, sizeof(g_buf));
    HXREQUIRE_EQ_INT(BUMP_OK, (int)r);
    HXREQUIRE_EQ_INT((int)sizeof(g_buf), (int)bump_capacity(&b));
    HXREQUIRE_EQ_INT(0, (int)bump_used(&b));
    HXREQUIRE_EQ_INT((int)sizeof(g_buf), (int)bump_remaining(&b));
}

HXTEST(init_null_handle_fails) {
    BumpResult r = bump_init(NULL, g_buf, sizeof(g_buf));
    HXREQUIRE_EQ_INT(BUMP_ERR_INVALID_ARG, (int)r);
}

HXTEST(init_null_region_fails) {
    BumpAllocator b;
    BumpResult r = bump_init(&b, NULL, 1024);
    HXREQUIRE_EQ_INT(BUMP_ERR_INVALID_ARG, (int)r);
}

HXTEST(init_zero_size_fails) {
    BumpAllocator b;
    BumpResult r = bump_init(&b, g_buf, 0);
    HXREQUIRE_EQ_INT(BUMP_ERR_INVALID_ARG, (int)r);
}

HXTEST(destroy_null_safe) {
    bump_destroy(NULL);   /* must not crash */
}

HXTEST(destroy_zeros_caller_region_fields) {
    /* Caller-provided region should NOT be freed by destroy.
     * The struct fields should be cleared so reuse-after-destroy
     * is detectable. */
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));
    bump_alloc(&b, 32);

    bump_destroy(&b);
    /* After destroy, capacity and used should be 0 (struct cleared). */
    HXREQUIRE_EQ_INT(0, (int)bump_capacity(&b));
    HXREQUIRE_EQ_INT(0, (int)bump_used(&b));

    /* The original buffer should be unmodified at the user level;
     * we wrote 32 bytes of garbage but the caller still owns the
     * buffer and didn't lose anything. */
}

/* ============================================================
 *  Basic allocation
 * ============================================================ */

HXTEST(alloc_single) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));

    void *p = bump_alloc(&b, 64);
    HXREQUIRE((p) != NULL);
    HXREQUIRE(bump_used(&b) >= 64);
    HXREQUIRE(bump_used(&b) < 64 + BUMP_DEFAULT_ALIGNMENT);
}

HXTEST(alloc_advances_position) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));

    void *p1 = bump_alloc(&b, 100);
    void *p2 = bump_alloc(&b, 100);
    HXREQUIRE((p1) != NULL);
    HXREQUIRE((p2) != NULL);
    HXREQUIRE(p2 > p1);
    /* p2 should be at least 100 bytes past p1. */
    HXREQUIRE((uintptr_t)p2 - (uintptr_t)p1 >= 100);
}

HXTEST(alloc_zero_size_returns_null) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));
    void *p = bump_alloc(&b, 0);
    HXREQUIRE((p) == NULL);
}

HXTEST(alloc_too_big_returns_null) {
    BumpAllocator b;
    bump_init(&b, g_buf, 256);
    void *p = bump_alloc(&b, 1000);
    HXREQUIRE((p) == NULL);
    /* Failed alloc shouldn't have changed the position. */
    HXREQUIRE_EQ_INT(0, (int)bump_used(&b));
}

HXTEST(alloc_fills_arena) {
    BumpAllocator b;
    bump_init(&b, g_buf, 256);
    /* Fill exactly. */
    void *p = bump_alloc_aligned(&b, 256, 1);
    HXREQUIRE((p) != NULL);
    /* Should be out of room now. */
    void *p2 = bump_alloc_aligned(&b, 1, 1);
    HXREQUIRE((p2) == NULL);
}

HXTEST(alloc_just_past_capacity_fails) {
    BumpAllocator b;
    bump_init(&b, g_buf, 256);
    /* 257 doesn't fit. */
    void *p = bump_alloc_aligned(&b, 257, 1);
    HXREQUIRE((p) == NULL);
    HXREQUIRE_EQ_INT(0, (int)bump_used(&b));
}

/* ============================================================
 *  Alignment
 * ============================================================ */

HXTEST(default_alignment_is_8) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));

    /* Each bump_alloc should give an 8-byte-aligned address. */
    for (int i = 0; i < 10; i++) {
        void *p = bump_alloc(&b, 7);   /* odd size */
        HXREQUIRE((p) != NULL);
        HXREQUIRE_EQ_INT(0, (int)((uintptr_t)p & 0x7));
    }
}

HXTEST(alloc_aligned_to_specific_boundary) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));

    /* Use 1-byte alignment first to advance to odd offset. */
    bump_alloc_aligned(&b, 1, 1);

    /* Now request 16-byte alignment. */
    void *p = bump_alloc_aligned(&b, 32, 16);
    HXREQUIRE((p) != NULL);
    HXREQUIRE_EQ_INT(0, (int)((uintptr_t)p & 0xF));
}

HXTEST(alloc_aligned_32_byte_boundary) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));
    void *p = bump_alloc_aligned(&b, 100, 32);
    HXREQUIRE((p) != NULL);
    HXREQUIRE_EQ_INT(0, (int)((uintptr_t)p & 0x1F));
}

HXTEST(non_power_of_two_alignment_rejected) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));
    void *p = bump_alloc_aligned(&b, 32, 7);   /* 7 is not pow2 */
    HXREQUIRE((p) == NULL);
    void *q = bump_alloc_aligned(&b, 32, 12);  /* 12 is not pow2 */
    HXREQUIRE((q) == NULL);
}

/* ============================================================
 *  Reset behavior
 * ============================================================ */

HXTEST(reset_returns_position_to_zero) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));
    bump_alloc(&b, 100);
    bump_alloc(&b, 200);
    HXREQUIRE(bump_used(&b) >= 300);

    bump_reset(&b);
    HXREQUIRE_EQ_INT(0, (int)bump_used(&b));
}

HXTEST(reset_allows_full_reuse) {
    BumpAllocator b;
    bump_init(&b, g_buf, 256);
    /* Fill it. */
    while (bump_alloc_aligned(&b, 1, 1)) {}
    /* Out of space now. */
    HXREQUIRE((bump_alloc_aligned(&b, 1, 1)) == NULL);

    bump_reset(&b);
    /* Should be allocatable again. */
    void *p = bump_alloc_aligned(&b, 1, 1);
    HXREQUIRE((p) != NULL);
}

HXTEST(reset_clears_peak) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));
    bump_alloc(&b, 500);
    HXREQUIRE(bump_peak(&b) >= 500);
    bump_reset(&b);
    HXREQUIRE_EQ_INT(0, (int)bump_peak(&b));
}

/* ============================================================
 *  Mark / rewind
 *
 *  Mark/rewind lets callers carve out a "transaction" — allocate
 *  some stuff, then later either commit (do nothing) or roll
 *  back (rewind to the saved mark). The spawn handler uses this
 *  to reclaim a child VM's allocations on its halt.
 * ============================================================ */

HXTEST(mark_returns_current_offset) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));
    HXREQUIRE_EQ_INT(0, (int)bump_mark(&b));
    bump_alloc(&b, 100);
    /* After a 100-byte alloc the offset has advanced by AT LEAST
     * 100 (might be more due to alignment of subsequent allocs,
     * but here we're the only allocator). */
    BumpMark m = bump_mark(&b);
    HXREQUIRE(m >= 100);
}

HXTEST(rewind_drops_recent_allocs) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));
    bump_alloc(&b, 200);
    BumpMark m = bump_mark(&b);
    bump_alloc(&b, 500);
    HXREQUIRE(bump_used(&b) >= 700);
    bump_rewind_to(&b, m);
    HXREQUIRE_EQ_INT((int)m, (int)bump_used(&b));
}

HXTEST(rewind_allows_reuse_of_freed_space) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf) /* 4 KB */);
    BumpMark m = bump_mark(&b);
    /* Allocate something large, then rewind, then allocate again. */
    void *p1 = bump_alloc(&b, 2000);
    HXREQUIRE(p1 != NULL);
    bump_rewind_to(&b, m);
    void *p2 = bump_alloc(&b, 2000);
    HXREQUIRE(p2 != NULL);
    /* The second allocation should reuse the same region. */
    HXREQUIRE(p1 == p2);
}

HXTEST(rewind_preserves_peak) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));
    BumpMark m = bump_mark(&b);
    bump_alloc(&b, 1500);
    size_t peak_before = bump_peak(&b);
    HXREQUIRE(peak_before >= 1500);
    bump_rewind_to(&b, m);
    /* Peak should NOT have rewound — diagnostics value of "what
     * was the high-water mark we ever saw" survives rewinds. */
    HXREQUIRE_EQ_INT((int)peak_before, (int)bump_peak(&b));
}

HXTEST(rewind_to_future_offset_is_noop) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));
    bump_alloc(&b, 100);
    BumpMark cur = bump_mark(&b);
    /* Try to rewind to a position FORWARD of current — should
     * never extend forward. */
    bump_rewind_to(&b, cur + 1000);
    HXREQUIRE_EQ_INT((int)cur, (int)bump_used(&b));
}

HXTEST(rewind_nested_marks) {
    /* Pattern that matches the spawn handler: a parent transaction
     * containing a child transaction. Rewinding the child mark
     * should not affect parent allocations. */
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));

    BumpMark outer = bump_mark(&b);
    bump_alloc(&b, 100);     /* parent allocation */

    BumpMark inner = bump_mark(&b);
    bump_alloc(&b, 500);     /* child allocation */
    HXREQUIRE(bump_used(&b) >= 600);

    bump_rewind_to(&b, inner);
    /* Parent allocation still survives. */
    HXREQUIRE(bump_used(&b) >= 100);
    HXREQUIRE(bump_used(&b) < 600);

    bump_rewind_to(&b, outer);
    HXREQUIRE_EQ_INT(0, (int)bump_used(&b));
}

/* ============================================================
 *  Peak tracking
 * ============================================================ */

HXTEST(peak_tracks_high_water_mark) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));

    bump_alloc(&b, 100);
    size_t peak1 = bump_peak(&b);
    HXREQUIRE(peak1 >= 100);

    bump_alloc(&b, 500);
    size_t peak2 = bump_peak(&b);
    HXREQUIRE(peak2 > peak1);
    HXREQUIRE(peak2 >= 600);
}

HXTEST(peak_persists_until_reset) {
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));

    bump_alloc(&b, 1000);
    size_t peak_after = bump_peak(&b);
    HXREQUIRE(peak_after >= 1000);

    /* Peak shouldn't change just because no new alloc happened. */
    HXREQUIRE_EQ_INT((int)peak_after, (int)bump_peak(&b));
}

/* ============================================================
 *  Content integrity
 * ============================================================ */

HXTEST(allocations_dont_overlap) {
    /* Write distinct patterns to each allocation and verify they
     * don't trample each other. */
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));

    void *p1 = bump_alloc(&b, 100);
    void *p2 = bump_alloc(&b, 100);
    void *p3 = bump_alloc(&b, 100);

    memset(p1, 0xAA, 100);
    memset(p2, 0xBB, 100);
    memset(p3, 0xCC, 100);

    /* Verify each region still has its own pattern. */
    for (int i = 0; i < 100; i++) {
        HXREQUIRE_EQ_INT(0xAA, ((uint8_t *)p1)[i]);
        HXREQUIRE_EQ_INT(0xBB, ((uint8_t *)p2)[i]);
        HXREQUIRE_EQ_INT(0xCC, ((uint8_t *)p3)[i]);
    }
}

HXTEST(allocation_within_region) {
    /* Sanity: returned pointers are within the region. */
    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));

    for (int i = 0; i < 20; i++) {
        void *p = bump_alloc(&b, 50);
        HXREQUIRE((p) != NULL);
        HXREQUIRE((uint8_t *)p >= g_buf);
        HXREQUIRE((uint8_t *)p + 50 <= g_buf + sizeof(g_buf));
    }
}

/* ============================================================
 *  Typical use case integration
 * ============================================================ */

HXTEST(typical_use_pattern) {
    /* Simulate "allocate a bunch of small structs, use them,
     * reset for next batch". */
    typedef struct { int a, b, c; char name[20]; } Item;

    BumpAllocator b;
    bump_init(&b, g_buf, sizeof(g_buf));

    /* Allocate 20 items. */
    Item *items[20];
    for (int i = 0; i < 20; i++) {
        items[i] = bump_alloc(&b, sizeof(Item));
        HXREQUIRE((items[i]) != NULL);
        items[i]->a = i;
        items[i]->b = i * 2;
        items[i]->c = i * 3;
        snprintf(items[i]->name, sizeof(items[i]->name), "item_%d", i);
    }

    /* Verify all items intact. */
    for (int i = 0; i < 20; i++) {
        HXREQUIRE_EQ_INT(i, items[i]->a);
        HXREQUIRE_EQ_INT(i * 2, items[i]->b);
        HXREQUIRE_EQ_INT(i * 3, items[i]->c);
        char expected[20];
        snprintf(expected, sizeof(expected), "item_%d", i);
        HXREQUIRE_EQ_INT(0, strcmp(items[i]->name, expected));
    }

    /* Reset; now do another batch. */
    bump_reset(&b);

    Item *new_items[10];
    for (int i = 0; i < 10; i++) {
        new_items[i] = bump_alloc(&b, sizeof(Item));
        HXREQUIRE((new_items[i]) != NULL);
        new_items[i]->a = -i;
    }
    /* First new item should occupy the same address as the first
     * old item — reset returns to position 0. */
    HXREQUIRE(new_items[0] == items[0]);
}

/* ============================================================
 *  Main
 * ============================================================ */

HXTESTS_MAIN()
