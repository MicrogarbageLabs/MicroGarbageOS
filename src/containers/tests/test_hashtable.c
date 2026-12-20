/* Tests for the generic hash table module.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "hashtable"
#include "hxtests.h"
#include "containers/hashtable.h"

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Module-local state for the value-free callback tests. */
static int g_free_calls = 0;
static void counting_free(void *p) { g_free_calls++; free(p); }

HXTEST(create_and_destroy) {
    HashTable *ht = ht_create(0);
    HXREQUIRE((ht) != NULL);
    HXREQUIRE_EQ_INT(0, (int)ht_count(ht));
    ht_destroy(ht, NULL);
}

HXTEST(destroy_null) {
    /* Should not crash. */
    ht_destroy(NULL, NULL);
    ht_destroy(NULL, counting_free);
}

HXTEST(get_missing_returns_null) {
    HashTable *ht = ht_create(0);
    HXREQUIRE((ht) != NULL);
    HXREQUIRE((ht_get(ht, "nope")) == NULL);
    HXREQUIRE((ht_get(ht, "")) == NULL);
    ht_destroy(ht, NULL);
}

HXTEST(insert_and_retrieve) {
    HashTable *ht = ht_create(0);
    HXREQUIRE((ht) != NULL);

    int x = 42;
    HXREQUIRE_EQ_INT(0, ht_set(ht, "answer", &x));
    HXREQUIRE_EQ_INT(1, (int)ht_count(ht));
    HXREQUIRE((const void *)(&x) == (const void *)(ht_get(ht, "answer")));

    ht_destroy(ht, NULL);
}

HXTEST(overwrite_keeps_count) {
    HashTable *ht = ht_create(0);
    int a = 1, b = 2;
    ht_set(ht, "k", &a);
    HXREQUIRE_EQ_INT(1, (int)ht_count(ht));
    ht_set(ht, "k", &b);
    HXREQUIRE_EQ_INT(1, (int)ht_count(ht));
    HXREQUIRE((const void *)(&b) == (const void *)(ht_get(ht, "k")));
    ht_destroy(ht, NULL);
}

HXTEST(delete_present) {
    HashTable *ht = ht_create(0);
    int x = 1;
    ht_set(ht, "k", &x);
    HXREQUIRE_EQ_INT(1, ht_delete(ht, "k", NULL));
    HXREQUIRE_EQ_INT(0, (int)ht_count(ht));
    HXREQUIRE((ht_get(ht, "k")) == NULL);
    ht_destroy(ht, NULL);
}

HXTEST(delete_absent) {
    HashTable *ht = ht_create(0);
    HXREQUIRE_EQ_INT(0, ht_delete(ht, "nope", NULL));
    int x = 1;
    ht_set(ht, "k", &x);
    HXREQUIRE_EQ_INT(0, ht_delete(ht, "other", NULL));  /* different key, ditto */
    ht_destroy(ht, NULL);
}

HXTEST(collision_chain_delete) {
    /* Small bucket count + many keys = guaranteed collisions.
     * Delete every other one to exercise head/middle/tail
     * unlinking of chain entries. */
    HashTable *ht = ht_create(4);
    HXREQUIRE((ht) != NULL);

    char keybuf[16];
    static int values[20];
    for (int i = 0; i < 10; i++) {
        snprintf(keybuf, sizeof keybuf, "key_%d", i);
        values[i] = i * 10;
        HXREQUIRE_EQ_INT(0, ht_set(ht, keybuf, &values[i]));
    }

    for (int i = 0; i < 10; i += 2) {
        snprintf(keybuf, sizeof keybuf, "key_%d", i);
        HXREQUIRE_EQ_INT(1, ht_delete(ht, keybuf, NULL));
    }

    for (int i = 0; i < 10; i++) {
        snprintf(keybuf, sizeof keybuf, "key_%d", i);
        void *v = ht_get(ht, keybuf);
        if (i % 2 == 0) {
            HXREQUIRE((v) == NULL);
        } else {
            HXREQUIRE((const void *)(&values[i]) == (const void *)(v));
        }
    }
    HXREQUIRE_EQ_INT(5, (int)ht_count(ht));

    ht_destroy(ht, NULL);
}

HXTEST(resize_preserves_entries) {
    /* 1000 items starting from 4 buckets → ~8 doublings, all
     * entries must remain findable. */
    HashTable *ht = ht_create(4);
    HXREQUIRE((ht) != NULL);

    static int values[1000];
    char keybuf[32];

    for (int i = 0; i < 1000; i++) {
        snprintf(keybuf, sizeof keybuf, "item_%06d", i);
        values[i] = i;
        HXREQUIRE_EQ_INT(0, ht_set(ht, keybuf, &values[i]));
    }
    HXREQUIRE_EQ_INT(1000, (int)ht_count(ht));

    for (int i = 0; i < 1000; i++) {
        snprintf(keybuf, sizeof keybuf, "item_%06d", i);
        int *v = ht_get(ht, keybuf);
        HXREQUIRE((v) != NULL);
        HXREQUIRE_EQ_INT(i, *v);
    }

    ht_destroy(ht, NULL);
}

HXTEST(value_free_callback) {
    HashTable *ht = ht_create(0);
    HXREQUIRE((ht) != NULL);

    g_free_calls = 0;

    /* 50 heap-allocated values. */
    for (int i = 0; i < 50; i++) {
        char keybuf[16];
        snprintf(keybuf, sizeof keybuf, "k%d", i);
        int *p = malloc(sizeof *p);
        HXREQUIRE((p) != NULL);
        *p = i;
        HXREQUIRE_EQ_INT(0, ht_set(ht, keybuf, p));
    }

    /* Delete 10 via the callback. */
    for (int i = 0; i < 10; i++) {
        char keybuf[16];
        snprintf(keybuf, sizeof keybuf, "k%d", i);
        HXREQUIRE_EQ_INT(1, ht_delete(ht, keybuf, counting_free));
    }
    HXREQUIRE_EQ_INT(10, g_free_calls);

    /* Destroy frees the remaining 40 via the same callback. */
    ht_destroy(ht, counting_free);
    HXREQUIRE_EQ_INT(50, g_free_calls);
}

HXTEST(null_value_is_legal) {
    /* NULL is a valid stored value. ht_get can't distinguish
     * "stored as NULL" from "absent" — caller has to use count
     * or delete-return for presence. */
    HashTable *ht = ht_create(0);
    HXREQUIRE_EQ_INT(0, ht_set(ht, "k", NULL));
    HXREQUIRE_EQ_INT(1, (int)ht_count(ht));
    HXREQUIRE((ht_get(ht, "k")) == NULL);
    HXREQUIRE_EQ_INT(1, ht_delete(ht, "k", NULL));   /* confirms presence */
    HXREQUIRE_EQ_INT(0, (int)ht_count(ht));
    ht_destroy(ht, NULL);
}

HXTEST(empty_string_key) {
    HashTable *ht = ht_create(0);
    int x = 7;
    HXREQUIRE_EQ_INT(0, ht_set(ht, "", &x));
    HXREQUIRE((const void *)(&x) == (const void *)(ht_get(ht, "")));
    HXREQUIRE_EQ_INT(1, ht_delete(ht, "", NULL));
    ht_destroy(ht, NULL);
}

/* ============================================================
 *  Custom allocator
 * ============================================================ */

/* A tracking allocator that counts alloc/free calls. Lets us
 * verify the table is actually using the allocator we gave it
 * and that destroy frees everything. */
static int alloc_calls = 0;
static int free_calls_tracked = 0;

static void *tracking_alloc(size_t n) {
    alloc_calls++;
    return malloc(n);
}
static void tracking_free(void *p) {
    if (p) free_calls_tracked++;   /* don't count free(NULL) */
    free(p);
}

HXTEST(custom_allocator_routes_through) {
    alloc_calls = 0;
    free_calls_tracked = 0;

    HashTable *ht = ht_create_with_allocator(0, tracking_alloc, tracking_free);
    HXREQUIRE((ht) != NULL);
    HXREQUIRE(alloc_calls >= 2);   /* at least: HashTable struct + bucket array */

    int x = 42;
    int before = alloc_calls;
    HXREQUIRE_EQ_INT(0, ht_set(ht, "key", &x));
    HXREQUIRE(alloc_calls > before);   /* set caused at least one alloc */

    HXREQUIRE((const void *)(&x) == (const void *)(ht_get(ht, "key")));

    int allocs_before_destroy = alloc_calls;
    ht_destroy(ht, NULL);
    /* Destroy didn't alloc anything new */
    HXREQUIRE_EQ_INT(allocs_before_destroy, alloc_calls);
    /* Destroy freed everything: the alloc count and free count
     * should now match. */
    HXREQUIRE_EQ_INT(alloc_calls, free_calls_tracked);
}

HXTEST(null_allocator_uses_default) {
    /* Passing NULL for both should be equivalent to ht_create. */
    HashTable *ht = ht_create_with_allocator(0, NULL, NULL);
    HXREQUIRE((ht) != NULL);
    int x = 1;
    HXREQUIRE_EQ_INT(0, ht_set(ht, "k", &x));
    HXREQUIRE((const void *)(&x) == (const void *)(ht_get(ht, "k")));
    ht_destroy(ht, NULL);
}

/* A "bump" allocator that never frees — the canonical embedded
 * pattern. Confirms ht_set works even when ht_free is a no-op. */
static uint8_t bump_pool[16384];
static size_t  bump_used = 0;

static void *bump_alloc(size_t n) {
    /* Align allocations to 8 bytes to match what most allocators
     * give callers (and what some platforms require for pointers). */
    bump_used = (bump_used + 7u) & ~(size_t)7u;
    if (bump_used + n > sizeof bump_pool) return NULL;
    void *p = &bump_pool[bump_used];
    bump_used += n;
    return p;
}
static void bump_free(void *p) { (void)p; }   /* no-op */

HXTEST(bump_allocator_no_free) {
    bump_used = 0;
    HashTable *ht = ht_create_with_allocator(8, bump_alloc, bump_free);
    HXREQUIRE((ht) != NULL);

    /* Insert 50 items. None of the inserts should fail — pool is
     * big enough — and destroy must complete cleanly even though
     * bump_free does nothing. */
    int values[50];
    char keybuf[16];
    for (int i = 0; i < 50; i++) {
        snprintf(keybuf, sizeof keybuf, "k_%d", i);
        values[i] = i;
        HXREQUIRE_EQ_INT(0, ht_set(ht, keybuf, &values[i]));
    }
    HXREQUIRE_EQ_INT(50, (int)ht_count(ht));

    /* All entries still findable. */
    for (int i = 0; i < 50; i++) {
        snprintf(keybuf, sizeof keybuf, "k_%d", i);
        int *v = ht_get(ht, keybuf);
        HXREQUIRE((v) != NULL);
        HXREQUIRE_EQ_INT(i, *v);
    }

    /* Destroy must not crash. The pool memory stays valid until
     * the caller resets bump_used, which is exactly the contract
     * the bump allocator implies. */
    ht_destroy(ht, NULL);
}

HXTESTS_MAIN()
