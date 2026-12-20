/* Tests for avlhash (hash table with AVL-tree buckets, one node pool).
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "avlhash"
#include "hxtests.h"
#include "containers/avlhash.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct { uint32_t key; uint32_t val; } Ent;

static int ent_cmp(const void *a, const void *b) {
    uint32_t x = ((const Ent *)a)->key, y = ((const Ent *)b)->key;
    return (x > y) - (x < y);
}
/* Knuth multiplicative hash on the key. */
static uint32_t ent_hash(const void *k) {
    return ((const Ent *)k)->key * 2654435761u;
}
/* Pathological hash: everything lands in bucket 0 (forces the AVL
 * collision path to carry the whole table in one tree). */
static uint32_t hash_zero(const void *k) { (void)k; return 0; }

/* ============================================================
 *  Sizing + init
 * ============================================================ */

HXTEST(pool_bytes_macro_matches_function) {
    HXREQUIRE_EQ_INT((int)AVLHASH_POOL_BYTES(64, sizeof(Ent)), (int)avlhash_pool_bytes(64, sizeof(Ent)));
}

HXTEST(init_rejects_bad_args) {
    uint32_t buckets[8];
    uint8_t  pool[AVLHASH_POOL_BYTES(8, sizeof(Ent))];
    AvlHash  h;
    HXREQUIRE(!avlhash_init(NULL, buckets, 8, ent_hash, ent_cmp, pool, sizeof pool, sizeof(Ent)));
    HXREQUIRE(!avlhash_init(&h, NULL, 8, ent_hash, ent_cmp, pool, sizeof pool, sizeof(Ent)));
    HXREQUIRE(!avlhash_init(&h, buckets, 0, ent_hash, ent_cmp, pool, sizeof pool, sizeof(Ent)));
    HXREQUIRE(!avlhash_init(&h, buckets, 8, NULL, ent_cmp, pool, sizeof pool, sizeof(Ent)));
    HXREQUIRE(!avlhash_init(&h, buckets, 8, ent_hash, NULL, pool, sizeof pool, sizeof(Ent)));
    HXREQUIRE(!avlhash_init(&h, buckets, 8, ent_hash, ent_cmp, NULL, sizeof pool, sizeof(Ent)));
    HXREQUIRE(!avlhash_init(&h, buckets, 8, ent_hash, ent_cmp, pool, 0, sizeof(Ent)));
    HXREQUIRE(!avlhash_init(&h, buckets, 8, ent_hash, ent_cmp, pool, sizeof pool, 0));
    /* a valid init succeeds */
    HXREQUIRE(avlhash_init(&h, buckets, 8, ent_hash, ent_cmp, pool, sizeof pool, sizeof(Ent)));
    HXREQUIRE(avlhash_empty(&h));
}

/* ============================================================
 *  Basic insert / find / contains
 * ============================================================ */

HXTEST(insert_find) {
    uint32_t buckets[8];
    uint8_t  pool[AVLHASH_POOL_BYTES(32, sizeof(Ent))];
    AvlHash  h;
    avlhash_init(&h, buckets, 8, ent_hash, ent_cmp, pool, sizeof pool, sizeof(Ent));

    for (uint32_t i = 0; i < 10; i++) {
        Ent e = { i, i * 100u };
        HXREQUIRE(avlhash_insert(&h, &e));
    }
    HXREQUIRE_EQ_INT(10, (int)avlhash_count(&h));

    for (uint32_t i = 0; i < 10; i++) {
        Ent q = { i, 0 }, out;
        HXREQUIRE(avlhash_contains(&h, &q));
        HXREQUIRE(avlhash_find(&h, &q, &out));
        HXREQUIRE_EQ_INT((int)(i * 100u), (int)out.val);   /* value retrieved */
    }
    Ent miss = { 999, 0 };
    HXREQUIRE(!avlhash_contains(&h, &miss));
    HXREQUIRE(!avlhash_find(&h, &miss, NULL));
}

HXTEST(duplicate_rejected) {
    uint32_t buckets[4];
    uint8_t  pool[AVLHASH_POOL_BYTES(8, sizeof(Ent))];
    AvlHash  h;
    avlhash_init(&h, buckets, 4, ent_hash, ent_cmp, pool, sizeof pool, sizeof(Ent));

    Ent a = { 5, 1 };
    HXREQUIRE(avlhash_insert(&h, &a));
    Ent b = { 5, 2 };                 /* same key, different value */
    HXREQUIRE(!avlhash_insert(&h, &b));  /* set semantics: rejected */
    HXREQUIRE_EQ_INT(1, (int)avlhash_count(&h));
    Ent out;
    HXREQUIRE(avlhash_find(&h, &a, &out));
    HXREQUIRE_EQ_INT(1, (int)out.val);   /* original value kept */
}

/* ============================================================
 *  Remove
 * ============================================================ */

HXTEST(remove) {
    uint32_t buckets[8];
    uint8_t  pool[AVLHASH_POOL_BYTES(32, sizeof(Ent))];
    AvlHash  h;
    avlhash_init(&h, buckets, 8, ent_hash, ent_cmp, pool, sizeof pool, sizeof(Ent));

    for (uint32_t i = 0; i < 12; i++) { Ent e = { i, i }; avlhash_insert(&h, &e); }

    Ent q = { 7, 0 }, out;
    HXREQUIRE(avlhash_remove(&h, &q, &out));
    HXREQUIRE_EQ_INT(7, (int)out.val);
    HXREQUIRE_EQ_INT(11, (int)avlhash_count(&h));
    HXREQUIRE(!avlhash_contains(&h, &q));
    HXREQUIRE(!avlhash_remove(&h, &q, NULL));   /* already gone */

    /* everything else still present */
    for (uint32_t i = 0; i < 12; i++) {
        Ent k = { i, 0 };
        if (i == 7) HXREQUIRE(!avlhash_contains(&h, &k));
        else        HXREQUIRE(avlhash_contains(&h, &k));
    }
}

/* ============================================================
 *  Collision path: force the whole table into one AVL bucket.
 * ============================================================ */

HXTEST(single_bucket_avl) {
    enum { N = 200 };
    uint32_t buckets[1];
    static uint8_t pool[AVLHASH_POOL_BYTES(N, sizeof(Ent))];
    AvlHash  h;
    /* hash_zero -> every key collides into bucket 0's AVL tree. */
    avlhash_init(&h, buckets, 1, hash_zero, ent_cmp, pool, sizeof pool, sizeof(Ent));

    for (uint32_t i = 0; i < N; i++) { Ent e = { i, i + 1u }; HXREQUIRE(avlhash_insert(&h, &e)); }
    HXREQUIRE_EQ_INT(N, (int)avlhash_count(&h));
    for (uint32_t i = 0; i < N; i++) {
        Ent k = { i, 0 }, out;
        HXREQUIRE(avlhash_find(&h, &k, &out));
        HXREQUIRE_EQ_INT((int)(i + 1u), (int)out.val);
    }
    /* remove the evens; odds remain, count halves. */
    for (uint32_t i = 0; i < N; i += 2) { Ent k = { i, 0 }; HXREQUIRE(avlhash_remove(&h, &k, NULL)); }
    HXREQUIRE_EQ_INT(N / 2, (int)avlhash_count(&h));
    for (uint32_t i = 0; i < N; i++) {
        Ent k = { i, 0 };
        if (i % 2 == 0) HXREQUIRE(!avlhash_contains(&h, &k));
        else            HXREQUIRE(avlhash_contains(&h, &k));
    }
}

/* ============================================================
 *  Pool exhaustion is shared across buckets
 * ============================================================ */

HXTEST(pool_exhaustion) {
    uint32_t buckets[8];
    uint8_t  pool[AVLHASH_POOL_BYTES(4, sizeof(Ent))];   /* 4 total nodes */
    AvlHash  h;
    avlhash_init(&h, buckets, 8, ent_hash, ent_cmp, pool, sizeof pool, sizeof(Ent));

    for (uint32_t i = 0; i < 4; i++) { Ent e = { i, i }; HXREQUIRE(avlhash_insert(&h, &e)); }
    HXREQUIRE(avlhash_full(&h));
    Ent over = { 100, 0 };
    HXREQUIRE(!avlhash_insert(&h, &over));      /* shared pool exhausted */

    Ent k0 = { 0, 0 };
    HXREQUIRE(avlhash_remove(&h, &k0, NULL));   /* free one */
    HXREQUIRE(avlhash_insert(&h, &over));       /* now fits (any bucket) */
    HXREQUIRE_EQ_INT(4, (int)avlhash_count(&h));
}

/* ============================================================
 *  foreach visits every entry exactly once
 * ============================================================ */

typedef struct { int n; uint64_t key_sum; } Acc;
static void accumulate(const void *elem, void *user) {
    Acc *a = (Acc *)user;
    a->n++;
    a->key_sum += ((const Ent *)elem)->key;
}

HXTEST(foreach_visits_all) {
    uint32_t buckets[8];
    uint8_t  pool[AVLHASH_POOL_BYTES(32, sizeof(Ent))];
    AvlHash  h;
    avlhash_init(&h, buckets, 8, ent_hash, ent_cmp, pool, sizeof pool, sizeof(Ent));

    uint64_t expect = 0;
    for (uint32_t i = 0; i < 20; i++) { Ent e = { i, i }; avlhash_insert(&h, &e); expect += i; }

    Acc acc = { 0, 0 };
    avlhash_foreach(&h, accumulate, &acc);
    HXREQUIRE_EQ_INT(20, acc.n);
    HXREQUIRE(acc.key_sum == expect);
}

HXTEST(clear_resets) {
    uint32_t buckets[8];
    uint8_t  pool[AVLHASH_POOL_BYTES(16, sizeof(Ent))];
    AvlHash  h;
    avlhash_init(&h, buckets, 8, ent_hash, ent_cmp, pool, sizeof pool, sizeof(Ent));
    for (uint32_t i = 0; i < 10; i++) { Ent e = { i, i }; avlhash_insert(&h, &e); }
    avlhash_clear(&h);
    HXREQUIRE(avlhash_empty(&h));
    HXREQUIRE_EQ_INT(0, (int)avlhash_count(&h));
    Ent e = { 42, 1 };
    HXREQUIRE(avlhash_insert(&h, &e));          /* usable after clear */
    Ent k = { 42, 0 };
    HXREQUIRE(avlhash_contains(&h, &k));
}

HXTESTS_MAIN()
