/* Integration test: bump allocator backed by slab_stack.
 *
 * Verifies that bump_init_from_slab correctly requests memory from
 * a slab allocator, allocates from the resulting region, and frees
 * the region back on destroy.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "bump_on_slab"
#include "hxtests.h"
#include "memory/bump.h"
#include "memory/slab_stack.h"

#include <stdint.h>
#include <string.h>

static uint8_t g_region[64 * 1024];

HXTEST(bump_from_slab_basic) {
    /* Set up a slab with a 1KB bin (bin 5). */
    SlabConfig cfg = {0};
    cfg.bucket_counts[5] = 2;   /* two 1024-byte blocks */
    SlabAllocator slab;
    slab_init(&slab, g_region, sizeof(g_region), &cfg, slab_null_locker);

    /* Request 800 bytes (rounds up to bin 5's 1024). */
    BumpAllocator b;
    BumpResult r = bump_init_from_slab(&b, &slab, 800);
    HXREQUIRE_EQ_INT(BUMP_OK, (int)r);
    HXREQUIRE_EQ_INT(800, (int)bump_capacity(&b));

    /* Slab should report one block in use (the 1KB one). */
    HXREQUIRE_EQ_INT(1, (int)slab.bins[5].blocks_in_use);

    /* Allocate from bump. */
    void *p1 = bump_alloc(&b, 100);
    HXREQUIRE((p1) != NULL);
    void *p2 = bump_alloc(&b, 200);
    HXREQUIRE((p2) != NULL);
    /* Pointer should be inside the bump region. */
    HXREQUIRE(b.region != NULL);
    HXREQUIRE((uint8_t *)p1 >= b.region);
    HXREQUIRE((uint8_t *)p1 + 100 <= b.region + b.region_bytes);

    /* Destroy — should return the chunk to the slab. */
    bump_destroy(&b);
    HXREQUIRE_EQ_INT(0, (int)slab.bins[5].blocks_in_use);

    slab_destroy(&slab);
}

HXTEST(bump_from_slab_exhausted) {
    /* Slab has only one 1KB block. First bump grabs it; second fails. */
    SlabConfig cfg = {0};
    cfg.bucket_counts[5] = 1;
    SlabAllocator slab;
    slab_init(&slab, g_region, sizeof(g_region), &cfg, slab_null_locker);

    BumpAllocator b1, b2;
    HXREQUIRE_EQ_INT(BUMP_OK, (int)bump_init_from_slab(&b1, &slab, 800));
    HXREQUIRE_EQ_INT(BUMP_ERR_NO_SPACE, (int)bump_init_from_slab(&b2, &slab, 800));

    /* After destroy of b1, slab has the block back. */
    bump_destroy(&b1);
    HXREQUIRE_EQ_INT(BUMP_OK, (int)bump_init_from_slab(&b2, &slab, 800));

    bump_destroy(&b2);
    slab_destroy(&slab);
}

HXTEST(bump_from_slab_request_too_large) {
    /* Asking for more than the biggest configured bin → fail. */
    SlabConfig cfg = {0};
    cfg.bucket_counts[2] = 4;   /* 128-byte bin only */
    SlabAllocator slab;
    slab_init(&slab, g_region, sizeof(g_region), &cfg, slab_null_locker);

    /* Ask for 1000 bytes; slab can only do 128. */
    BumpAllocator b;
    BumpResult r = bump_init_from_slab(&b, &slab, 1000);
    HXREQUIRE_EQ_INT(BUMP_ERR_NO_SPACE, (int)r);

    slab_destroy(&slab);
}

HXTEST(bump_from_slab_reset_doesnt_release_chunk) {
    /* bump_reset should NOT return the chunk to slab. */
    SlabConfig cfg = {0};
    cfg.bucket_counts[5] = 2;
    SlabAllocator slab;
    slab_init(&slab, g_region, sizeof(g_region), &cfg, slab_null_locker);

    BumpAllocator b;
    bump_init_from_slab(&b, &slab, 800);
    HXREQUIRE_EQ_INT(1, (int)slab.bins[5].blocks_in_use);

    bump_alloc(&b, 100);
    bump_reset(&b);
    /* Slab should still see the chunk as in use. */
    HXREQUIRE_EQ_INT(1, (int)slab.bins[5].blocks_in_use);

    bump_destroy(&b);
    HXREQUIRE_EQ_INT(0, (int)slab.bins[5].blocks_in_use);
    slab_destroy(&slab);
}

HXTEST(bump_from_slab_many_cycles) {
    /* Create/destroy bump arena many times. Slab should return to
     * empty state after each cycle. */
    SlabConfig cfg = {0};
    cfg.bucket_counts[6] = 3;   /* 2KB bins */
    SlabAllocator slab;
    slab_init(&slab, g_region, sizeof(g_region), &cfg, slab_null_locker);

    for (int cycle = 0; cycle < 50; cycle++) {
        BumpAllocator b;
        HXREQUIRE_EQ_INT(BUMP_OK, (int)bump_init_from_slab(&b, &slab, 1500));

        /* Use the arena. */
        for (int i = 0; i < 10; i++) {
            void *p = bump_alloc(&b, 100);
            HXREQUIRE((p) != NULL);
        }

        bump_destroy(&b);
    }

    /* All blocks freed; slab should report zero in use. */
    HXREQUIRE_EQ_INT(0, (int)slab.bins[6].blocks_in_use);
    /* Counters should reflect all those alloc/free cycles. */
    HXREQUIRE_EQ_INT(50, (int)slab.alloc_count);
    HXREQUIRE_EQ_INT(50, (int)slab.free_count);

    slab_destroy(&slab);
}

HXTESTS_MAIN()
