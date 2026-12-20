/* Tests for slist (singly-linked list over a node pool).
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "slist"
#include "hxtests.h"
#include "containers/slist.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

HXTEST(pool_bytes_macro_matches_function) {
    HXREQUIRE_EQ_INT((int)SLIST_POOL_BYTES(64, sizeof(int)), (int)slist_pool_bytes(64, sizeof(int)));
    HXREQUIRE_EQ_INT((int)SLIST_POOL_BYTES(10, 40), (int)slist_pool_bytes(10, 40));
}

HXTEST(node_smaller_than_dlist) {
    /* The whole point: slist node = 4 + elem; dlist node = 8 + elem.
     * For the same capacity, slist's pool is smaller. */
    HXREQUIRE(SLIST_POOL_BYTES(100, sizeof(int)) <
           (size_t)(100 * (8 + sizeof(int))));
}

HXTEST(init_capacity_from_pool) {
    uint8_t pool[SLIST_POOL_BYTES(8, sizeof(int))];
    SList l;
    HXREQUIRE(slist_init(&l, pool, sizeof pool, sizeof(int)));
    HXREQUIRE_EQ_INT(8, (int)l.capacity);
    HXREQUIRE(slist_empty(&l));
}

HXTEST(init_rejects_bad_args) {
    uint8_t pool[64];
    SList l;
    HXREQUIRE(!slist_init(NULL, pool, sizeof pool, sizeof(int)));
    HXREQUIRE(!slist_init(&l, NULL, sizeof pool, sizeof(int)));
    HXREQUIRE(!slist_init(&l, pool, sizeof pool, 0));
    HXREQUIRE(!slist_init(&l, pool, 0, sizeof(int)));
}

HXTEST(push_back_pop_front_is_fifo) {
    uint8_t pool[SLIST_POOL_BYTES(8, sizeof(int))];
    SList l;
    slist_init(&l, pool, sizeof pool, sizeof(int));
    for (int i = 0; i < 5; i++) HXREQUIRE(slist_push_back(&l, &i));
    for (int i = 0; i < 5; i++) {
        int v = -1; HXREQUIRE(slist_pop_front(&l, &v)); HXREQUIRE_EQ_INT(i, v);
    }
    HXREQUIRE(slist_empty(&l));
}

HXTEST(push_front_pop_front_is_lifo) {
    uint8_t pool[SLIST_POOL_BYTES(8, sizeof(int))];
    SList l;
    slist_init(&l, pool, sizeof pool, sizeof(int));
    for (int i = 0; i < 5; i++) HXREQUIRE(slist_push_front(&l, &i));
    for (int i = 4; i >= 0; i--) {
        int v = -1; HXREQUIRE(slist_pop_front(&l, &v)); HXREQUIRE_EQ_INT(i, v);
    }
}

HXTEST(pop_back_correct) {
    /* pop_back is O(n) but must be correct: build 1..5, pop from back. */
    uint8_t pool[SLIST_POOL_BYTES(8, sizeof(int))];
    SList l;
    slist_init(&l, pool, sizeof pool, sizeof(int));
    for (int i = 1; i <= 5; i++) slist_push_back(&l, &i);
    for (int i = 5; i >= 1; i--) {
        int v = -1; HXREQUIRE(slist_pop_back(&l, &v)); HXREQUIRE_EQ_INT(i, v);
    }
    HXREQUIRE(slist_empty(&l));
}

HXTEST(pop_back_single_element) {
    uint8_t pool[SLIST_POOL_BYTES(4, sizeof(int))];
    SList l;
    slist_init(&l, pool, sizeof pool, sizeof(int));
    int x = 42;
    slist_push_back(&l, &x);
    int v = 0;
    HXREQUIRE(slist_pop_back(&l, &v));
    HXREQUIRE_EQ_INT(42, v);
    HXREQUIRE(slist_empty(&l));
    /* head and tail both reset — pushing again works */
    HXREQUIRE(slist_push_front(&l, &x));
    HXREQUIRE_EQ_INT(1, (int)slist_count(&l));
}

HXTEST(front_back_peek) {
    uint8_t pool[SLIST_POOL_BYTES(8, sizeof(int))];
    SList l;
    slist_init(&l, pool, sizeof pool, sizeof(int));
    int a = 10, b = 20, c = 30;
    slist_push_back(&l, &a); slist_push_back(&l, &b); slist_push_back(&l, &c);
    int v = 0;
    HXREQUIRE(slist_front(&l, &v)); HXREQUIRE_EQ_INT(10, v);
    HXREQUIRE(slist_back(&l, &v));  HXREQUIRE_EQ_INT(30, v);
    HXREQUIRE_EQ_INT(3, (int)slist_count(&l));
}

HXTEST(push_rejects_when_full) {
    uint8_t pool[SLIST_POOL_BYTES(3, sizeof(int))];
    SList l;
    slist_init(&l, pool, sizeof pool, sizeof(int));
    int x = 1;
    HXREQUIRE(slist_push_back(&l, &x));
    HXREQUIRE(slist_push_back(&l, &x));
    HXREQUIRE(slist_push_back(&l, &x));
    HXREQUIRE(slist_full(&l));
    HXREQUIRE(!slist_push_back(&l, &x));
    HXREQUIRE(!slist_push_front(&l, &x));
}

HXTEST(pop_empty_returns_zero) {
    uint8_t pool[SLIST_POOL_BYTES(4, sizeof(int))];
    SList l;
    slist_init(&l, pool, sizeof pool, sizeof(int));
    int v = 99;
    HXREQUIRE(!slist_pop_front(&l, &v));
    HXREQUIRE(!slist_pop_back(&l, &v));
    HXREQUIRE_EQ_INT(99, v);
}

HXTEST(node_reuse_after_pop) {
    uint8_t pool[SLIST_POOL_BYTES(3, sizeof(int))];
    SList l;
    slist_init(&l, pool, sizeof pool, sizeof(int));
    for (int round = 0; round < 4; round++) {
        for (int i = 0; i < 3; i++) HXREQUIRE(slist_push_back(&l, &i));
        HXREQUIRE(slist_full(&l));
        for (int i = 0; i < 3; i++) { int v; HXREQUIRE(slist_pop_front(&l, &v)); }
        HXREQUIRE(slist_empty(&l));
    }
}

HXTEST(forward_iteration) {
    uint8_t pool[SLIST_POOL_BYTES(8, sizeof(int))];
    SList l;
    slist_init(&l, pool, sizeof pool, sizeof(int));
    for (int i = 0; i < 5; i++) slist_push_back(&l, &i);
    int expected = 0;
    for (uint32_t it = slist_begin(&l); it != SLIST_NIL; it = slist_next(&l, it)) {
        int v; HXREQUIRE(slist_get(&l, it, &v));
        HXREQUIRE_EQ_INT(expected, v); expected++;
    }
    HXREQUIRE_EQ_INT(5, expected);
}

typedef struct { int id; char name[12]; } Thing;

HXTEST(struct_payload) {
    uint8_t pool[SLIST_POOL_BYTES(4, sizeof(Thing))];
    SList l;
    HXREQUIRE(slist_init(&l, pool, sizeof pool, sizeof(Thing)));
    Thing a = { 1, "alpha" }, b = { 2, "beta" };
    slist_push_back(&l, &a); slist_push_back(&l, &b);
    Thing out;
    HXREQUIRE(slist_pop_front(&l, &out));
    HXREQUIRE_EQ_INT(1, out.id); HXREQUIRE_EQ_STR("alpha", out.name);
    HXREQUIRE(slist_pop_front(&l, &out));
    HXREQUIRE_EQ_INT(2, out.id); HXREQUIRE_EQ_STR("beta", out.name);
}

HXTESTS_MAIN()
