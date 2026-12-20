/* Tests for bitset (fixed-size bit set over caller word storage).
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "bitset"
#include "hxtests.h"
#include "containers/bitset.h"

#include <stdint.h>

HXTEST(sizing_macros_match_functions) {
    HXREQUIRE_EQ_INT((int)BITSET_WORDS(70), (int)bitset_words(70));   /* 3 */
    HXREQUIRE_EQ_INT((int)BITSET_BYTES(70), (int)bitset_bytes(70));   /* 12 */
    HXREQUIRE_EQ_INT(1, (int)bitset_words(1));
    HXREQUIRE_EQ_INT(1, (int)bitset_words(32));
    HXREQUIRE_EQ_INT(2, (int)bitset_words(33));
}

HXTEST(clear_all_and_set_all) {
    uint32_t w[BITSET_WORDS(64)];
    Bitset bs; bitset_init(&bs, w, 64);

    bitset_clear_all(&bs);
    HXREQUIRE_EQ_INT(0, (int)bitset_popcount(&bs));
    HXREQUIRE(bitset_find_first_set(&bs) == BITSET_NPOS);
    HXREQUIRE_EQ_INT(0, (int)bitset_find_first_clear(&bs));

    bitset_set_all(&bs);
    HXREQUIRE_EQ_INT(64, (int)bitset_popcount(&bs));
    HXREQUIRE_EQ_INT(0, (int)bitset_find_first_set(&bs));
    HXREQUIRE(bitset_find_first_clear(&bs) == BITSET_NPOS);   /* full */
}

HXTEST(set_clear_test) {
    uint32_t w[BITSET_WORDS(100)];
    Bitset bs; bitset_init(&bs, w, 100);
    bitset_clear_all(&bs);

    bitset_set(&bs, 0);
    bitset_set(&bs, 42);
    bitset_set(&bs, 99);
    HXREQUIRE(bitset_test(&bs, 0));
    HXREQUIRE(bitset_test(&bs, 42));
    HXREQUIRE(bitset_test(&bs, 99));
    HXREQUIRE(!bitset_test(&bs, 1));
    HXREQUIRE(!bitset_test(&bs, 41));
    HXREQUIRE_EQ_INT(3, (int)bitset_popcount(&bs));

    bitset_clear(&bs, 42);
    HXREQUIRE(!bitset_test(&bs, 42));
    HXREQUIRE_EQ_INT(2, (int)bitset_popcount(&bs));

    /* out of range: ignored / reads false */
    bitset_set(&bs, 100);
    bitset_set(&bs, 5000);
    HXREQUIRE(!bitset_test(&bs, 100));
    HXREQUIRE_EQ_INT(2, (int)bitset_popcount(&bs));
}

/* Allocate-by-find pattern: find a clear bit, mark it used, repeat. */
HXTEST(allocate_pattern) {
    uint32_t w[BITSET_WORDS(10)];
    Bitset bs; bitset_init(&bs, w, 10);
    bitset_clear_all(&bs);

    for (int i = 0; i < 10; i++) {
        size_t slot = bitset_find_first_clear(&bs);
        HXREQUIRE_EQ_INT(i, (int)slot);     /* lowest free, in order */
        bitset_set(&bs, slot);
    }
    HXREQUIRE_EQ_INT(10, (int)bitset_popcount(&bs));
    HXREQUIRE(bitset_find_first_clear(&bs) == BITSET_NPOS);   /* exhausted */

    /* free a middle slot -> next allocate returns exactly it (hint rewinds) */
    bitset_clear(&bs, 4);
    HXREQUIRE_EQ_INT(4, (int)bitset_find_first_clear(&bs));
    bitset_set(&bs, 4);
    HXREQUIRE(bitset_find_first_clear(&bs) == BITSET_NPOS);
}

/* Cross-word boundary find. */
HXTEST(cross_word) {
    uint32_t w[BITSET_WORDS(70)];
    Bitset bs; bitset_init(&bs, w, 70);
    bitset_clear_all(&bs);

    for (int i = 0; i < 64; i++) bitset_set(&bs, (size_t)i);  /* fill word 0+1 lower */
    HXREQUIRE_EQ_INT(64, (int)bitset_find_first_clear(&bs));     /* first free is bit 64 */
    HXREQUIRE_EQ_INT(64, (int)bitset_popcount(&bs));
}

/* Tail bits beyond nbits must never read as a free/used slot. */
HXTEST(tail_bits_ignored) {
    uint32_t w[BITSET_WORDS(40)];     /* 2 words; 24 tail bits in word 1 */
    Bitset bs; bitset_init(&bs, w, 40);

    bitset_set_all(&bs);
    HXREQUIRE_EQ_INT(40, (int)bitset_popcount(&bs));            /* not 64 */
    HXREQUIRE(bitset_find_first_clear(&bs) == BITSET_NPOS);     /* truly full, tail not "free" */

    bitset_clear_all(&bs);
    for (int i = 0; i < 40; i++) {
        size_t s = bitset_find_first_clear(&bs);
        HXREQUIRE(s < 40);                                      /* never a tail index */
        bitset_set(&bs, s);
    }
    HXREQUIRE_EQ_INT(40, (int)bitset_popcount(&bs));
    HXREQUIRE(bitset_find_first_clear(&bs) == BITSET_NPOS);
}

HXTESTS_MAIN()
