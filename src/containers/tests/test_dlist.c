/* Tests for dlist (doubly-linked list over a node pool).
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "dlist"
#include "hxtests.h"
#include "containers/dlist.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ============================================================
 *  Sizing
 * ============================================================ */

HXTEST(pool_bytes_macro_matches_function) {
    HXREQUIRE_EQ_INT((int)DLIST_POOL_BYTES(64, sizeof(int)), (int)dlist_pool_bytes(64, sizeof(int)));
    HXREQUIRE_EQ_INT((int)DLIST_POOL_BYTES(10, 40), (int)dlist_pool_bytes(10, 40));
}

HXTEST(init_capacity_from_pool) {
    uint8_t pool[DLIST_POOL_BYTES(8, sizeof(int))];
    DList l;
    HXREQUIRE(dlist_init(&l, pool, sizeof pool, sizeof(int)));
    HXREQUIRE_EQ_INT(8, (int)l.capacity);
    HXREQUIRE(dlist_empty(&l));
    HXREQUIRE(!dlist_full(&l));
}

HXTEST(init_rejects_bad_args) {
    uint8_t pool[64];
    DList l;
    HXREQUIRE(!dlist_init(NULL, pool, sizeof pool, sizeof(int)));
    HXREQUIRE(!dlist_init(&l, NULL, sizeof pool, sizeof(int)));
    HXREQUIRE(!dlist_init(&l, pool, sizeof pool, 0));
    HXREQUIRE(!dlist_init(&l, pool, 0, sizeof(int)));   /* zero capacity */
}

/* ============================================================
 *  Basic push / pop
 * ============================================================ */

HXTEST(push_back_pop_front_is_fifo) {
    uint8_t pool[DLIST_POOL_BYTES(8, sizeof(int))];
    DList l;
    dlist_init(&l, pool, sizeof pool, sizeof(int));

    for (int i = 0; i < 5; i++) HXREQUIRE(dlist_push_back(&l, &i));
    HXREQUIRE_EQ_INT(5, (int)dlist_count(&l));

    for (int i = 0; i < 5; i++) {
        int v = -1;
        HXREQUIRE(dlist_pop_front(&l, &v));
        HXREQUIRE_EQ_INT(i, v);
    }
    HXREQUIRE(dlist_empty(&l));
}

HXTEST(push_front_pop_front_is_lifo) {
    uint8_t pool[DLIST_POOL_BYTES(8, sizeof(int))];
    DList l;
    dlist_init(&l, pool, sizeof pool, sizeof(int));

    for (int i = 0; i < 5; i++) HXREQUIRE(dlist_push_front(&l, &i));
    for (int i = 4; i >= 0; i--) {
        int v = -1;
        HXREQUIRE(dlist_pop_front(&l, &v));
        HXREQUIRE_EQ_INT(i, v);
    }
}

HXTEST(push_back_pop_back_is_lifo) {
    uint8_t pool[DLIST_POOL_BYTES(8, sizeof(int))];
    DList l;
    dlist_init(&l, pool, sizeof pool, sizeof(int));

    for (int i = 0; i < 5; i++) HXREQUIRE(dlist_push_back(&l, &i));
    for (int i = 4; i >= 0; i--) {
        int v = -1;
        HXREQUIRE(dlist_pop_back(&l, &v));
        HXREQUIRE_EQ_INT(i, v);
    }
}

HXTEST(front_back_peek) {
    uint8_t pool[DLIST_POOL_BYTES(8, sizeof(int))];
    DList l;
    dlist_init(&l, pool, sizeof pool, sizeof(int));

    int a = 10, b = 20, c = 30;
    dlist_push_back(&l, &a);
    dlist_push_back(&l, &b);
    dlist_push_back(&l, &c);

    int v = 0;
    HXREQUIRE(dlist_front(&l, &v)); HXREQUIRE_EQ_INT(10, v);
    HXREQUIRE(dlist_back(&l, &v));  HXREQUIRE_EQ_INT(30, v);
    HXREQUIRE_EQ_INT(3, (int)dlist_count(&l));   /* peek didn't consume */
}

/* ============================================================
 *  Capacity / empty edge cases
 * ============================================================ */

HXTEST(push_rejects_when_full) {
    uint8_t pool[DLIST_POOL_BYTES(3, sizeof(int))];
    DList l;
    dlist_init(&l, pool, sizeof pool, sizeof(int));

    int x = 1;
    HXREQUIRE(dlist_push_back(&l, &x));
    HXREQUIRE(dlist_push_back(&l, &x));
    HXREQUIRE(dlist_push_back(&l, &x));
    HXREQUIRE(dlist_full(&l));
    HXREQUIRE(!dlist_push_back(&l, &x));   /* pool exhausted */
    HXREQUIRE(!dlist_push_front(&l, &x));
    HXREQUIRE_EQ_INT(3, (int)dlist_count(&l));
}

HXTEST(pop_empty_returns_zero) {
    uint8_t pool[DLIST_POOL_BYTES(4, sizeof(int))];
    DList l;
    dlist_init(&l, pool, sizeof pool, sizeof(int));

    int v = 99;
    HXREQUIRE(!dlist_pop_front(&l, &v));
    HXREQUIRE(!dlist_pop_back(&l, &v));
    HXREQUIRE_EQ_INT(99, v);               /* out untouched */
    HXREQUIRE(!dlist_front(&l, &v));
    HXREQUIRE(!dlist_back(&l, &v));
}

HXTEST(node_reuse_after_pop) {
    /* Pop everything, push again — free list must recycle nodes so we
     * can refill to capacity repeatedly. */
    uint8_t pool[DLIST_POOL_BYTES(3, sizeof(int))];
    DList l;
    dlist_init(&l, pool, sizeof pool, sizeof(int));

    for (int round = 0; round < 4; round++) {
        for (int i = 0; i < 3; i++) HXREQUIRE(dlist_push_back(&l, &i));
        HXREQUIRE(dlist_full(&l));
        for (int i = 0; i < 3; i++) { int v; HXREQUIRE(dlist_pop_front(&l, &v)); }
        HXREQUIRE(dlist_empty(&l));
    }
}

HXTEST(clear_resets) {
    uint8_t pool[DLIST_POOL_BYTES(4, sizeof(int))];
    DList l;
    dlist_init(&l, pool, sizeof pool, sizeof(int));
    int x = 5;
    dlist_push_back(&l, &x); dlist_push_back(&l, &x);
    dlist_clear(&l);
    HXREQUIRE(dlist_empty(&l));
    HXREQUIRE_EQ_INT(0, (int)dlist_count(&l));
    /* usable after clear */
    HXREQUIRE(dlist_push_back(&l, &x));
}

/* ============================================================
 *  Iteration
 * ============================================================ */

HXTEST(forward_iteration) {
    uint8_t pool[DLIST_POOL_BYTES(8, sizeof(int))];
    DList l;
    dlist_init(&l, pool, sizeof pool, sizeof(int));
    for (int i = 0; i < 5; i++) dlist_push_back(&l, &i);

    int expected = 0;
    for (uint32_t it = dlist_begin(&l); it != DLIST_NIL; it = dlist_next(&l, it)) {
        int v; HXREQUIRE(dlist_get(&l, it, &v));
        HXREQUIRE_EQ_INT(expected, v);
        expected++;
    }
    HXREQUIRE_EQ_INT(5, expected);
}

HXTEST(backward_iteration) {
    uint8_t pool[DLIST_POOL_BYTES(8, sizeof(int))];
    DList l;
    dlist_init(&l, pool, sizeof pool, sizeof(int));
    for (int i = 0; i < 5; i++) dlist_push_back(&l, &i);

    int expected = 4;
    for (uint32_t it = dlist_rbegin(&l); it != DLIST_NIL; it = dlist_prev(&l, it)) {
        int v; HXREQUIRE(dlist_get(&l, it, &v));
        HXREQUIRE_EQ_INT(expected, v);
        expected--;
    }
    HXREQUIRE_EQ_INT(-1, expected);
}

/* ============================================================
 *  Arbitrary payload types
 * ============================================================ */

typedef struct { int id; char name[12]; } Thing;

HXTEST(struct_payload) {
    uint8_t pool[DLIST_POOL_BYTES(4, sizeof(Thing))];
    DList l;
    HXREQUIRE(dlist_init(&l, pool, sizeof pool, sizeof(Thing)));

    Thing a = { 1, "alpha" }, b = { 2, "beta" };
    HXREQUIRE(dlist_push_back(&l, &a));
    HXREQUIRE(dlist_push_back(&l, &b));

    Thing out;
    HXREQUIRE(dlist_pop_front(&l, &out));
    HXREQUIRE_EQ_INT(1, out.id);
    HXREQUIRE_EQ_STR("alpha", out.name);
    HXREQUIRE(dlist_pop_front(&l, &out));
    HXREQUIRE_EQ_INT(2, out.id);
    HXREQUIRE_EQ_STR("beta", out.name);
}

HXTESTS_MAIN()
