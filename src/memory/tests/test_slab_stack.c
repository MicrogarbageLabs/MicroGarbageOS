/* Tests for slab_stack allocator.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "slab_stack"
#include "hxtests.h"
#include "memory/slab_stack.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Big enough buffer for any reasonable test config. */
static uint8_t g_region[64 * 1024];

/* ============================================================
 *  Helpers
 * ============================================================ */

static SlabConfig small_config(void) {
    /* Small allocator: a handful of bins, modest counts. */
    SlabConfig cfg = {0};
    cfg.bucket_counts[0] = 4;   /* 32B   */
    cfg.bucket_counts[1] = 4;   /* 64B   */
    cfg.bucket_counts[2] = 4;   /* 128B  */
    cfg.bucket_counts[3] = 2;   /* 256B  */
    return cfg;
}

/* ============================================================
 *  Init / sizing
 * ============================================================ */

HXTEST(init_basic) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    SlabResult r = slab_init(&a, g_region, sizeof(g_region), &cfg,
                              slab_null_locker);
    HXREQUIRE_EQ_INT(SLAB_OK, (int)r);
    /* Total managed: 4*32 + 4*64 + 4*128 + 2*256 = 128+256+512+512 = 1408. */
    HXREQUIRE_EQ_INT(1408, (int)a.total_bytes_managed);
    HXREQUIRE_EQ_INT(0, (int)a.total_bytes_in_use);
    slab_destroy(&a);
}

HXTEST(init_null_handle_fails) {
    SlabConfig cfg = small_config();
    SlabResult r = slab_init(NULL, g_region, sizeof(g_region), &cfg,
                              slab_null_locker);
    HXREQUIRE_EQ_INT(SLAB_ERR_INVALID_ARG, (int)r);
}

HXTEST(init_null_region_fails) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    SlabResult r = slab_init(&a, NULL, 1024, &cfg, slab_null_locker);
    HXREQUIRE_EQ_INT(SLAB_ERR_INVALID_ARG, (int)r);
}

HXTEST(init_null_config_fails) {
    SlabAllocator a;
    SlabResult r = slab_init(&a, g_region, sizeof(g_region), NULL,
                              slab_null_locker);
    HXREQUIRE_EQ_INT(SLAB_ERR_INVALID_ARG, (int)r);
}

HXTEST(init_region_too_small_fails) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    /* 100 bytes is way too small. */
    SlabResult r = slab_init(&a, g_region, 100, &cfg, slab_null_locker);
    HXREQUIRE_EQ_INT(SLAB_ERR_NO_SPACE, (int)r);
}

HXTEST(required_bytes_matches_actual) {
    SlabConfig cfg = small_config();
    size_t need = slab_required_bytes(&cfg);
    /* Should be enough for the init to succeed at exactly that size. */
    SlabAllocator a;
    SlabResult r = slab_init(&a, g_region, need, &cfg, slab_null_locker);
    HXREQUIRE_EQ_INT(SLAB_OK, (int)r);
}

HXTEST(required_bytes_null_returns_zero) {
    HXREQUIRE_EQ_INT(0, (int)slab_required_bytes(NULL));
}

HXTEST(empty_config_works) {
    /* All bucket counts zero. */
    SlabConfig cfg = {0};
    SlabAllocator a;
    SlabResult r = slab_init(&a, g_region, sizeof(g_region), &cfg,
                              slab_null_locker);
    HXREQUIRE_EQ_INT(SLAB_OK, (int)r);
    HXREQUIRE_EQ_INT(0, (int)a.total_bytes_managed);
    /* Any alloc should fail since no bins exist. */
    void *p = slab_alloc(&a, 16);
    HXREQUIRE((p) == NULL);
}

/* ============================================================
 *  Basic allocation
 * ============================================================ */

HXTEST(alloc_returns_nonnull) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p = slab_alloc(&a, 16);
    HXREQUIRE((p) != NULL);
    slab_destroy(&a);
}

HXTEST(alloc_rounds_up_to_smallest_bin) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    /* Asking for 1 byte should take a 32B block (bin 0). */
    void *p = slab_alloc(&a, 1);
    HXREQUIRE((p) != NULL);
    HXREQUIRE_EQ_INT(1, (int)a.bins[0].blocks_in_use);
    HXREQUIRE_EQ_INT(0, (int)a.bins[1].blocks_in_use);
    slab_destroy(&a);
}

HXTEST(alloc_picks_correct_bin) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    /* Asking for 50 bytes -> the 64B bin (bin 1). */
    void *p = slab_alloc(&a, 50);
    HXREQUIRE((p) != NULL);
    HXREQUIRE_EQ_INT(1, (int)a.bins[1].blocks_in_use);
    HXREQUIRE_EQ_INT(0, (int)a.bins[0].blocks_in_use);
    slab_destroy(&a);
}

HXTEST(alloc_zero_returns_null) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);
    void *p = slab_alloc(&a, 0);
    HXREQUIRE((p) == NULL);
    slab_destroy(&a);
}

HXTEST(alloc_too_big_returns_null) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);
    /* 2 MB > 1 MB max */
    void *p = slab_alloc(&a, 2 * 1024 * 1024);
    HXREQUIRE((p) == NULL);
    HXREQUIRE_EQ_INT(1, (int)a.failed_alloc_count);
    slab_destroy(&a);
}

HXTEST(exact_power_of_two_fits_its_own_bin) {
    /* The header sits outside the block, so a request of exactly a
     * bin's size takes that bin, not the next one up. */
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);
    uint8_t *p32 = slab_alloc(&a, 32);
    uint8_t *p64 = slab_alloc(&a, 64);
    HXREQUIRE(p32 != NULL && p64 != NULL);
    HXREQUIRE_EQ_INT(1, (int)a.bins[0].blocks_in_use);
    HXREQUIRE_EQ_INT(1, (int)a.bins[1].blocks_in_use);
    HXREQUIRE_EQ_INT(32, (int)slab_block_size(&a, p32));
    HXREQUIRE_EQ_INT(64, (int)slab_block_size(&a, p64));
    memset(p32, 0x11, 32);
    memset(p64, 0x22, 64);
    for (int i = 0; i < 32; i++) HXREQUIRE_EQ_INT(0x11, p32[i]);
    HXREQUIRE_EQ_INT(0, slab_bin_for_size(32));
    HXREQUIRE_EQ_INT(1, slab_bin_for_size(33));
    HXREQUIRE_EQ_INT(8, slab_bin_for_size(8 * 1024));     /* 32 << 8 */
    HXREQUIRE_EQ_INT(9, slab_bin_for_size(8 * 1024 + 1));
    slab_destroy(&a);
}

HXTEST(alloc_no_fallback_to_larger_bin) {
    /* Only big bins configured; small allocs should fail. */
    SlabConfig cfg = {0};
    cfg.bucket_counts[5] = 2;   /* 1KB bin only */
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    /* 32-byte alloc would fit in bin 0, but bin 0 doesn't exist.
     * No fallback to bin 5 — must fail. */
    void *p = slab_alloc(&a, 16);
    HXREQUIRE((p) == NULL);
    slab_destroy(&a);
}

HXTEST(alloc_returns_distinct_pointers) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p1 = slab_alloc(&a, 16);
    void *p2 = slab_alloc(&a, 16);
    void *p3 = slab_alloc(&a, 16);
    HXREQUIRE((p1) != NULL);
    HXREQUIRE((p2) != NULL);
    HXREQUIRE((p3) != NULL);
    HXREQUIRE(p1 != p2);
    HXREQUIRE(p2 != p3);
    HXREQUIRE(p1 != p3);
    slab_destroy(&a);
}

HXTEST(alloc_pointers_8_byte_aligned) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    for (int i = 0; i < 4; i++) {
        void *p = slab_alloc(&a, 32);
        HXREQUIRE((p) != NULL);
        HXREQUIRE_EQ_INT(0, (int)((uintptr_t)p & 0x7));
    }
    slab_destroy(&a);
}

/* ============================================================
 *  Bin exhaustion
 * ============================================================ */

HXTEST(alloc_exhausts_bin) {
    SlabConfig cfg = {0};
    cfg.bucket_counts[0] = 3;   /* exactly 3 blocks in bin 0 */
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p1 = slab_alloc(&a, 16);
    void *p2 = slab_alloc(&a, 16);
    void *p3 = slab_alloc(&a, 16);
    HXREQUIRE((p1) != NULL);
    HXREQUIRE((p2) != NULL);
    HXREQUIRE((p3) != NULL);
    /* 4th alloc should fail. */
    void *p4 = slab_alloc(&a, 16);
    HXREQUIRE((p4) == NULL);
    HXREQUIRE_EQ_INT(1, (int)a.failed_alloc_count);
    slab_destroy(&a);
}

HXTEST(alloc_after_free_succeeds) {
    SlabConfig cfg = {0};
    cfg.bucket_counts[0] = 1;
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p1 = slab_alloc(&a, 16);
    HXREQUIRE((p1) != NULL);
    void *p2 = slab_alloc(&a, 16);
    HXREQUIRE((p2) == NULL);   /* exhausted */

    slab_free(&a, p1);
    void *p3 = slab_alloc(&a, 16);
    HXREQUIRE((p3) != NULL);
    slab_destroy(&a);
}

/* ============================================================
 *  Free
 * ============================================================ */

HXTEST(free_null_safe) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);
    SlabResult r = slab_free(&a, NULL);
    HXREQUIRE_EQ_INT(SLAB_OK, (int)r);
    slab_destroy(&a);
}

HXTEST(free_updates_stats) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p = slab_alloc(&a, 16);
    HXREQUIRE_EQ_INT(1, (int)a.bins[0].blocks_in_use);
    HXREQUIRE_EQ_INT(32, (int)a.total_bytes_in_use);

    slab_free(&a, p);
    HXREQUIRE_EQ_INT(0, (int)a.bins[0].blocks_in_use);
    HXREQUIRE_EQ_INT(0, (int)a.total_bytes_in_use);
    HXREQUIRE_EQ_INT(1, (int)a.free_count);
    slab_destroy(&a);
}

#ifndef SLAB_NO_MAGIC
HXTEST(double_free_detected) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p = slab_alloc(&a, 16);
    SlabResult r1 = slab_free(&a, p);
    HXREQUIRE_EQ_INT(SLAB_OK, (int)r1);

    SlabResult r2 = slab_free(&a, p);
    HXREQUIRE_EQ_INT(SLAB_ERR_DOUBLE_FREE, (int)r2);
    slab_destroy(&a);
}

HXTEST(free_foreign_pointer_rejected) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    int local_var = 42;
    SlabResult r = slab_free(&a, &local_var);
    HXREQUIRE_EQ_INT(SLAB_ERR_FOREIGN_POINTER, (int)r);
    slab_destroy(&a);
}
#endif

/* ============================================================
 *  Realloc
 * ============================================================ */

HXTEST(realloc_null_is_alloc) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p = slab_realloc(&a, NULL, 20);
    HXREQUIRE((p) != NULL);
    HXREQUIRE_EQ_INT(32, (int)slab_block_size(&a, p));  /* 20 -> 32B bin */
    slab_destroy(&a);
}

HXTEST(realloc_zero_is_free) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p = slab_alloc(&a, 20);
    HXREQUIRE((p) != NULL);
    void *q = slab_realloc(&a, p, 0);
    HXREQUIRE((q) == NULL);
    /* block returned to its bin */
    HXREQUIRE_EQ_INT(0, (int)a.total_bytes_in_use);
    slab_destroy(&a);
}

HXTEST(realloc_within_bin_keeps_pointer) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p = slab_alloc(&a, 20);          /* 32B bin */
    memset(p, 0xAB, 20);
    void *p2 = slab_realloc(&a, p, 30);    /* still <= 32 */
    HXREQUIRE((const void *)(p) == (const void *)(p2));                  /* no move */
    HXREQUIRE_EQ_INT(0xAB, ((uint8_t *)p2)[0]);
    HXREQUIRE_EQ_INT(0xAB, ((uint8_t *)p2)[19]);
    slab_destroy(&a);
}

HXTEST(realloc_shrink_keeps_pointer) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p = slab_alloc(&a, 30);          /* 32B bin */
    void *p2 = slab_realloc(&a, p, 8);     /* shrink, still in 32B bin */
    HXREQUIRE((const void *)(p) == (const void *)(p2));                  /* shrink stays in place */
    slab_destroy(&a);
}

HXTEST(realloc_grow_past_bin_moves_and_copies) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p = slab_alloc(&a, 20);          /* 32B bin */
    memset(p, 0xAB, 20);
    void *p2 = slab_realloc(&a, p, 100);   /* needs 128B bin */
    HXREQUIRE((p2) != NULL);
    HXREQUIRE(p2 != p);                       /* moved */
    HXREQUIRE_EQ_INT(128, (int)slab_block_size(&a, p2));
    /* old payload preserved (copied the old 32B capacity) */
    HXREQUIRE_EQ_INT(0xAB, ((uint8_t *)p2)[0]);
    HXREQUIRE_EQ_INT(0xAB, ((uint8_t *)p2)[19]);
    slab_destroy(&a);
}

HXTEST(realloc_grow_failure_leaves_original_intact) {
    /* tiny config: exactly two 128B blocks, so we can exhaust them */
    SlabConfig cfg = {0};
    cfg.bucket_counts[1] = 1;   /* one 64B  */
    cfg.bucket_counts[2] = 2;   /* two 128B */
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *x = slab_alloc(&a, 100);   /* take 128B #1 */
    void *y = slab_alloc(&a, 100);   /* take 128B #2 — bin now full */
    HXREQUIRE((x) != NULL);
    HXREQUIRE((y) != NULL);

    void *small = slab_alloc(&a, 50); /* a 64B block */
    memset(small, 0xCD, 50);
    void *grown = slab_realloc(&a, small, 100); /* needs 128B: exhausted */
    HXREQUIRE((grown) == NULL);                          /* fails */
    /* original still valid + data intact */
    HXREQUIRE_EQ_INT(64, (int)slab_block_size(&a, small));
    HXREQUIRE_EQ_INT(0xCD, ((uint8_t *)small)[0]);
    HXREQUIRE_EQ_INT(0xCD, ((uint8_t *)small)[49]);
    slab_destroy(&a);
}

HXTEST(realloc_invalid_pointer_fails) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    int local = 7;
    void *r = slab_realloc(&a, &local, 64);  /* foreign pointer */
    HXREQUIRE((r) == NULL);
    slab_destroy(&a);
}

/* ============================================================
 *  Stats: peak tracking
 * ============================================================ */

HXTEST(peak_bytes_in_use) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p1 = slab_alloc(&a, 16);  /* +32 */
    void *p2 = slab_alloc(&a, 16);  /* +32 = 64 total */
    void *p3 = slab_alloc(&a, 100); /* +128 = 192 total */
    HXREQUIRE_EQ_INT(192, (int)a.peak_bytes_in_use);

    slab_free(&a, p2);
    HXREQUIRE_EQ_INT(192, (int)a.peak_bytes_in_use); /* peak should persist */
    HXREQUIRE_EQ_INT(160, (int)a.total_bytes_in_use);

    /* Allocate more, exceeding old peak. */
    void *p4 = slab_alloc(&a, 200);  /* +256 = 416 */
    HXREQUIRE_EQ_INT(416, (int)a.peak_bytes_in_use);

    slab_free(&a, p1);
    slab_free(&a, p3);
    slab_free(&a, p4);
    slab_destroy(&a);
}

HXTEST(per_bin_peak) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    /* Allocate 3 from bin 0. Free 1. Peak should be 3. */
    void *p1 = slab_alloc(&a, 16);
    void *p2 = slab_alloc(&a, 16);
    void *p3 = slab_alloc(&a, 16);
    HXREQUIRE_EQ_INT(3, (int)a.bins[0].peak_in_use);
    slab_free(&a, p2);
    HXREQUIRE_EQ_INT(3, (int)a.bins[0].peak_in_use);
    HXREQUIRE_EQ_INT(2, (int)a.bins[0].blocks_in_use);

    (void)p1; (void)p3;
    slab_destroy(&a);
}

HXTEST(counters) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *p1 = slab_alloc(&a, 16);
    void *p2 = slab_alloc(&a, 16);
    slab_free(&a, p1);
    slab_alloc(&a, 99999999);   /* should fail */

    HXREQUIRE_EQ_INT(2, (int)a.alloc_count);
    HXREQUIRE_EQ_INT(1, (int)a.free_count);
    HXREQUIRE(a.failed_alloc_count >= 1);

    (void)p2;
    slab_destroy(&a);
}

/* ============================================================
 *  Content integrity (allocations don't trample each other)
 * ============================================================ */

HXTEST(writes_dont_overlap) {
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    uint8_t *p1 = slab_alloc(&a, 32);
    uint8_t *p2 = slab_alloc(&a, 32);
    uint8_t *p3 = slab_alloc(&a, 32);

    memset(p1, 0xAA, 32);
    memset(p2, 0xBB, 32);
    memset(p3, 0xCC, 32);

    for (int i = 0; i < 32; i++) {
        HXREQUIRE_EQ_INT(0xAA, p1[i]);
        HXREQUIRE_EQ_INT(0xBB, p2[i]);
        HXREQUIRE_EQ_INT(0xCC, p3[i]);
    }
    slab_destroy(&a);
}

HXTEST(full_block_size_writable) {
    /* Verify we can actually use the full bin size, not just the
     * requested amount. */
    SlabConfig cfg = small_config();
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    /* Request 1 byte from bin 0 (32-byte block). We should be able
     * to write 32 bytes — that's what the bin gives us. */
    uint8_t *p = slab_alloc(&a, 1);
    memset(p, 0xEE, 32);   /* should not corrupt anything */
    /* Allocate another and verify the first is intact. */
    uint8_t *p2 = slab_alloc(&a, 1);
    memset(p2, 0xFF, 32);
    for (int i = 0; i < 32; i++) {
        HXREQUIRE_EQ_INT(0xEE, p[i]);
        HXREQUIRE_EQ_INT(0xFF, p2[i]);
    }
    slab_destroy(&a);
}

/* ============================================================
 *  Multi-bin stress
 * ============================================================ */

HXTEST(alloc_free_many) {
    /* Many allocations across multiple bins. */
    SlabConfig cfg = {0};
    cfg.bucket_counts[0] = 20;
    cfg.bucket_counts[1] = 10;
    cfg.bucket_counts[2] = 5;
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    void *ptrs[35];
    int idx = 0;
    for (int i = 0; i < 20; i++) ptrs[idx++] = slab_alloc(&a, 16);
    for (int i = 0; i < 10; i++) ptrs[idx++] = slab_alloc(&a, 50);
    for (int i = 0; i <  5; i++) ptrs[idx++] = slab_alloc(&a, 100);

    for (int i = 0; i < 35; i++) HXREQUIRE((ptrs[i]) != NULL);

    /* Free them all. */
    for (int i = 0; i < 35; i++) {
        SlabResult r = slab_free(&a, ptrs[i]);
        HXREQUIRE_EQ_INT(SLAB_OK, (int)r);
    }
    HXREQUIRE_EQ_INT(0, (int)a.total_bytes_in_use);
    slab_destroy(&a);
}

HXTEST(alloc_free_interleaved) {
    SlabConfig cfg = {0};
    cfg.bucket_counts[0] = 4;
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    /* Cycle through alloc/free to exercise the stack push/pop. */
    void *p1, *p2, *p3, *p4;
    for (int round = 0; round < 100; round++) {
        p1 = slab_alloc(&a, 16);
        p2 = slab_alloc(&a, 16);
        p3 = slab_alloc(&a, 16);
        p4 = slab_alloc(&a, 16);
        HXREQUIRE((p1) != NULL);
        HXREQUIRE((p2) != NULL);
        HXREQUIRE((p3) != NULL);
        HXREQUIRE((p4) != NULL);
        slab_free(&a, p2);
        slab_free(&a, p4);
        slab_free(&a, p1);
        slab_free(&a, p3);
    }
    HXREQUIRE_EQ_INT(0, (int)a.bins[0].blocks_in_use);
    slab_destroy(&a);
}

/* ============================================================
 *  Locker custom callback
 * ============================================================ */

static int g_lock_count = 0;
static int g_unlock_count = 0;

static uintptr_t counting_lock(void *ctx) {
    (void)ctx;
    g_lock_count++;
    return 0xDEAD0000u + g_lock_count;
}
static void counting_unlock(void *ctx, uintptr_t saved) {
    (void)ctx;
    /* Verify the saved value round-trips. */
    if ((saved & 0xFFFF0000u) != 0xDEAD0000u) {
        /* won't fail the test directly, just don't increment */
        return;
    }
    g_unlock_count++;
}

HXTEST(locker_called) {
    g_lock_count = 0;
    g_unlock_count = 0;

    SlabConfig cfg = small_config();
    SlabAllocator a;
    SlabLocker locker = { counting_lock, counting_unlock, NULL };
    slab_init(&a, g_region, sizeof(g_region), &cfg, locker);

    void *p = slab_alloc(&a, 16);
    slab_free(&a, p);

    /* Each alloc and free should have invoked lock/unlock once. */
    HXREQUIRE(g_lock_count >= 2);
    HXREQUIRE_EQ_INT(g_lock_count, g_unlock_count);
    slab_destroy(&a);
}

/* ============================================================
 *  Integration: real-world use pattern
 * ============================================================ */

HXTEST(typical_use_pattern) {
    /* Imagine a small allocator that services many small structs.
     * Item is 32 bytes, so it lands in bin 0 (the 32-byte bin): the
     * 8B header sits outside the block. */
    typedef struct { int id; char name[28]; } Item;

    SlabConfig cfg = {0};
    cfg.bucket_counts[0] = 16;  /* 32-byte bin */
    SlabAllocator a;
    slab_init(&a, g_region, sizeof(g_region), &cfg, slab_null_locker);

    Item *items[10];
    for (int i = 0; i < 10; i++) {
        items[i] = slab_alloc(&a, sizeof(Item));
        HXREQUIRE((items[i]) != NULL);
        items[i]->id = i;
        snprintf(items[i]->name, sizeof(items[i]->name), "item_%d", i);
    }

    /* Verify everything intact. */
    for (int i = 0; i < 10; i++) {
        HXREQUIRE_EQ_INT(i, items[i]->id);
        char expected[28];
        snprintf(expected, sizeof(expected), "item_%d", i);
        HXREQUIRE_EQ_INT(0, strcmp(items[i]->name, expected));
    }

    /* Free them all. */
    for (int i = 0; i < 10; i++) {
        slab_free(&a, items[i]);
    }
    HXREQUIRE_EQ_INT(0, (int)a.total_bytes_in_use);
    HXREQUIRE(a.peak_bytes_in_use >= 10 * 32);
    slab_destroy(&a);
}

/* ============================================================
 *  Main
 * ============================================================ */

HXTESTS_MAIN()
