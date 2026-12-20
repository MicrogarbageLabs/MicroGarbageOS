/* Tests for fixed_point.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "fixed_point"
#include "hxtests.h"
#include "math/fixed_point.h"

#include <math.h>
#include <stdio.h>

/* ============================================================
 *  Q16.16 — most commonly used, most thoroughly tested
 * ============================================================ */

HXTEST(q16_int_roundtrip) {
    for (int i = -100; i <= 100; i++) {
        HXREQUIRE_EQ_INT(i, q16_to_int(q16_from_int(i)));
    }
}

HXTEST(q16_float_roundtrip) {
    /* Values exactly representable in Q16.16 round-trip exactly. */
    HXREQUIRE_NEAR(0.5, q16_to_float(q16_from_float(0.5f)), 1e-6);
    HXREQUIRE_NEAR(0.25, q16_to_float(q16_from_float(0.25f)), 1e-6);
    HXREQUIRE_NEAR(-3.75, q16_to_float(q16_from_float(-3.75f)), 1e-6);
    HXREQUIRE_NEAR(100.0, q16_to_float(q16_from_float(100.0f)), 1e-6);
}

HXTEST(q16_one) {
    HXREQUIRE_EQ_INT(1, q16_to_int(Q16_ONE));
    HXREQUIRE_NEAR(1.0, q16_to_float(Q16_ONE), 1e-6);
}

HXTEST(q16_add) {
    q16_16_t a = q16_from_float(1.5f);
    q16_16_t b = q16_from_float(2.25f);
    q16_16_t c = q16_add(a, b);
    HXREQUIRE_NEAR(3.75, q16_to_float(c), 1e-6);
}

HXTEST(q16_sub) {
    q16_16_t a = q16_from_float(5.0f);
    q16_16_t b = q16_from_float(2.5f);
    HXREQUIRE_NEAR(2.5, q16_to_float(q16_sub(a, b)), 1e-6);
}

HXTEST(q16_mul) {
    /* 1.5 * 2.0 = 3.0 */
    q16_16_t a = q16_from_float(1.5f);
    q16_16_t b = q16_from_float(2.0f);
    HXREQUIRE_NEAR(3.0, q16_to_float(q16_mul(a, b)), 1e-4);

    /* 0.5 * 0.5 = 0.25 */
    a = q16_from_float(0.5f);
    b = q16_from_float(0.5f);
    HXREQUIRE_NEAR(0.25, q16_to_float(q16_mul(a, b)), 1e-4);

    /* -3.0 * 2.0 = -6.0 */
    a = q16_from_float(-3.0f);
    b = q16_from_float(2.0f);
    HXREQUIRE_NEAR(-6.0, q16_to_float(q16_mul(a, b)), 1e-4);
}

HXTEST(q16_div) {
    /* 6.0 / 2.0 = 3.0 */
    q16_16_t a = q16_from_float(6.0f);
    q16_16_t b = q16_from_float(2.0f);
    HXREQUIRE_NEAR(3.0, q16_to_float(q16_div(a, b)), 1e-4);

    /* 1.0 / 4.0 = 0.25 */
    a = q16_from_float(1.0f);
    b = q16_from_float(4.0f);
    HXREQUIRE_NEAR(0.25, q16_to_float(q16_div(a, b)), 1e-4);
}

HXTEST(q16_mac) {
    /* 1.0 + 2.0 * 3.0 = 7.0 */
    q16_16_t a = q16_from_float(1.0f);
    q16_16_t b = q16_from_float(2.0f);
    q16_16_t c = q16_from_float(3.0f);
    HXREQUIRE_NEAR(7.0, q16_to_float(q16_mac(a, b, c)), 1e-4);
}

HXTEST(q16_neg_abs) {
    HXREQUIRE_NEAR(-3.0, q16_to_float(q16_neg(q16_from_float(3.0f))), 1e-6);
    HXREQUIRE_NEAR(3.0, q16_to_float(q16_abs(q16_from_float(-3.0f))), 1e-6);
    HXREQUIRE_NEAR(3.0, q16_to_float(q16_abs(q16_from_float(3.0f))), 1e-6);
}

HXTEST(q16_sat_add_saturates) {
    /* Max + 1 saturates to Max. */
    q16_16_t r = q16_sat_add(Q16_MAX, q16_from_int(1));
    HXREQUIRE_EQ_INT(Q16_MAX, r);

    /* Min + (-1) saturates to Min. */
    r = q16_sat_add(Q16_MIN, q16_from_int(-1));
    HXREQUIRE_EQ_INT(Q16_MIN, r);
}

HXTEST(q16_sat_neg_min) {
    /* -Q16_MIN can't be represented; saturates to Q16_MAX. */
    HXREQUIRE_EQ_INT(Q16_MAX, q16_sat_neg(Q16_MIN));
}

HXTEST(q16_reciprocal) {
    /* 1 / 4.0 = 0.25 */
    q16_16_t r = q16_reciprocal(q16_from_float(4.0f));
    HXREQUIRE_NEAR(0.25, q16_to_float(r), 1e-3);
}

HXTEST(q16_int_round) {
    /* 1.4 → 1, 1.6 → 2, -1.4 → -1, -1.6 → -2 */
    HXREQUIRE_EQ_INT(1, q16_to_int_round(q16_from_float(1.4f)));
    HXREQUIRE_EQ_INT(2, q16_to_int_round(q16_from_float(1.6f)));
}

/* ============================================================
 *  Q15 — audio sample format
 * ============================================================ */

HXTEST(q15_float_roundtrip) {
    HXREQUIRE_NEAR(0.5, q15_to_float(q15_from_float(0.5f)), 1e-4);
    HXREQUIRE_NEAR(-0.5, q15_to_float(q15_from_float(-0.5f)), 1e-4);
    HXREQUIRE_NEAR(0.123, q15_to_float(q15_from_float(0.123f)), 1e-4);
}

HXTEST(q15_mul) {
    /* 0.5 * 0.5 = 0.25 */
    q15_t a = q15_from_float(0.5f);
    q15_t b = q15_from_float(0.5f);
    HXREQUIRE_NEAR(0.25, q15_to_float(q15_mul(a, b)), 1e-3);
}

HXTEST(q15_sat_mul) {
    /* Q15_MIN * Q15_MIN should saturate (would otherwise overflow). */
    q15_t r = q15_sat_mul(Q15_MIN, Q15_MIN);
    HXREQUIRE_EQ_INT(Q15_MAX, r);
}

/* ============================================================
 *  Q31
 * ============================================================ */

HXTEST(q31_float_roundtrip) {
    HXREQUIRE_NEAR(0.5, q31_to_float(q31_from_float(0.5f)), 1e-7);
    HXREQUIRE_NEAR(-0.5, q31_to_float(q31_from_float(-0.5f)), 1e-7);
}

HXTEST(q31_mul) {
    q31_t a = q31_from_float(0.5f);
    q31_t b = q31_from_float(0.5f);
    HXREQUIRE_NEAR(0.25, q31_to_float(q31_mul(a, b)), 1e-6);
}

/* ============================================================
 *  Q32.32 — phase accumulator format
 * ============================================================ */

HXTEST(q32_int_roundtrip) {
    HXREQUIRE_EQ_INT(100, (int)q32_to_int(q32_from_int(100)));
    HXREQUIRE_EQ_INT(-100, (int)q32_to_int(q32_from_int(-100)));
}

HXTEST(q32_float_roundtrip) {
    HXREQUIRE_NEAR(0.5, q32_to_float(q32_from_float(0.5f)), 1e-7);
    HXREQUIRE_NEAR(100.0, q32_to_float(q32_from_float(100.0f)), 1e-4);
}

HXTEST(q32_add_wraps) {
    /* Phase accumulator usage: at max + 1 we wrap (no saturate). */
    q32_32_t a = Q32_MAX;
    q32_32_t b = 1;
    q32_32_t r = q32_add(a, b);
    /* Should be negative (wrapped to min-ish). */
    HXREQUIRE(r < 0);
}

HXTEST(q32_sat_add) {
    /* Max + 1 saturates. */
    HXREQUIRE_EQ_INT(Q32_MAX, q32_sat_add(Q32_MAX, 1));
}

HXTEST(q32_scale_q16) {
    /* Scale a Q32.32 of 10.0 by Q16.16 0.5 → 5.0. */
    q32_32_t a = q32_from_int(10);
    q16_16_t s = q16_from_float(0.5f);
    q32_32_t r = q32_scale_q16(a, s);
    HXREQUIRE_NEAR(5.0, q32_to_float(r), 1e-4);
}

/* ============================================================
 *  Q48.16 — long counter format
 * ============================================================ */

HXTEST(q48_int_roundtrip) {
    /* Q48 holds very large integers — test with a big value. */
    int64_t big = (int64_t)1 << 40;
    HXREQUIRE(q48_to_int(q48_from_int(big)) == big);
}

HXTEST(q48_add) {
    q48_16_t a = q48_from_int(1000);
    q48_16_t b = q48_from_int(2000);
    HXREQUIRE(q48_to_int(q48_add(a, b)) == 3000);
}

HXTEST(q48_float_roundtrip) {
    HXREQUIRE_NEAR(0.5, q48_to_float(q48_from_float(0.5f)), 1e-4);
    HXREQUIRE_NEAR(1234.5, q48_to_float(q48_from_float(1234.5f)), 1e-3);
}

/* ============================================================
 *  Cross-format conversions
 * ============================================================ */

HXTEST(q15_to_q16) {
    q15_t s = q15_from_float(0.5f);
    q16_16_t r = q15_to_q16(s);
    HXREQUIRE_NEAR(0.5, q16_to_float(r), 1e-4);
}

HXTEST(q16_to_q32) {
    q16_16_t a = q16_from_int(42);
    q32_32_t b = q16_to_q32(a);
    HXREQUIRE_EQ_INT(42, (int)q32_to_int(b));
}

HXTEST(q32_to_q16_saturates) {
    /* A Q32.32 holding a very large value, converted to Q16.16,
     * should saturate. */
    q32_32_t big = q32_from_int(100000);  /* > Q16 max */
    q16_16_t r = q32_to_q16(big);
    HXREQUIRE_EQ_INT(Q16_MAX, r);
}

HXTESTS_MAIN()
