/* Tests for ring_buffer.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "ring_buffer"
#include "hxtests.h"
#include "containers/ring_buffer.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ============================================================
 *  Init and basic state
 * ============================================================ */

HXTEST(init_empty) {
    int storage[8];
    RingBuffer rb;
    rb_init(&rb, storage, 8, sizeof(int));

    HXREQUIRE_EQ_INT(0, (int)rb_count(&rb));
    HXREQUIRE(rb_empty(&rb));
    HXREQUIRE(!rb_full(&rb));
}

HXTEST(pop_empty_returns_zero) {
    int storage[4];
    RingBuffer rb;
    rb_init(&rb, storage, 4, sizeof(int));
    int out;
    HXREQUIRE_EQ_INT(0, rb_pop(&rb, &out));
}

HXTEST(peek_empty_returns_zero) {
    int storage[4];
    RingBuffer rb;
    rb_init(&rb, storage, 4, sizeof(int));
    int out;
    HXREQUIRE_EQ_INT(0, rb_peek(&rb, &out));
}

/* ============================================================
 *  Push and pop
 * ============================================================ */

HXTEST(push_pop_one) {
    int storage[4];
    RingBuffer rb;
    rb_init(&rb, storage, 4, sizeof(int));

    int in = 42, out = 0;
    rb_push(&rb, &in);
    HXREQUIRE_EQ_INT(1, (int)rb_count(&rb));
    HXREQUIRE(!rb_empty(&rb));

    HXREQUIRE_EQ_INT(1, rb_pop(&rb, &out));
    HXREQUIRE_EQ_INT(42, out);
    HXREQUIRE_EQ_INT(0, (int)rb_count(&rb));
    HXREQUIRE(rb_empty(&rb));
}

HXTEST(fifo_ordering) {
    int storage[8];
    RingBuffer rb;
    rb_init(&rb, storage, 8, sizeof(int));

    for (int i = 0; i < 5; i++) rb_push(&rb, &i);
    HXREQUIRE_EQ_INT(5, (int)rb_count(&rb));

    for (int i = 0; i < 5; i++) {
        int out;
        HXREQUIRE_EQ_INT(1, rb_pop(&rb, &out));
        HXREQUIRE_EQ_INT(i, out);
    }
    HXREQUIRE(rb_empty(&rb));
}

HXTEST(peek_does_not_consume) {
    int storage[4];
    RingBuffer rb;
    rb_init(&rb, storage, 4, sizeof(int));

    int in = 99, out = 0;
    rb_push(&rb, &in);

    HXREQUIRE_EQ_INT(1, rb_peek(&rb, &out));
    HXREQUIRE_EQ_INT(99, out);
    HXREQUIRE_EQ_INT(1, (int)rb_count(&rb));   /* still there */

    out = 0;
    HXREQUIRE_EQ_INT(1, rb_pop(&rb, &out));
    HXREQUIRE_EQ_INT(99, out);
}

/* ============================================================
 *  Overwrite behavior
 * ============================================================ */

HXTEST(overwrites_on_full) {
    int storage[4];
    RingBuffer rb;
    rb_init(&rb, storage, 4, sizeof(int));

    /* Push 4 — fills the buffer */
    for (int i = 0; i < 4; i++) rb_push(&rb, &i);
    HXREQUIRE(rb_full(&rb));
    HXREQUIRE_EQ_INT(4, (int)rb_count(&rb));

    /* Push a 5th — overwrites oldest, count stays at 4 */
    int extra = 100;
    rb_push(&rb, &extra);
    HXREQUIRE_EQ_INT(4, (int)rb_count(&rb));
    HXREQUIRE(rb_full(&rb));

    /* Pop order: 1, 2, 3, 100 (the 0 got overwritten). */
    int out;
    rb_pop(&rb, &out); HXREQUIRE_EQ_INT(1, out);
    rb_pop(&rb, &out); HXREQUIRE_EQ_INT(2, out);
    rb_pop(&rb, &out); HXREQUIRE_EQ_INT(3, out);
    rb_pop(&rb, &out); HXREQUIRE_EQ_INT(100, out);
}

HXTEST(many_overwrites) {
    /* Push 100 elements into a 4-slot buffer. The last 4 should
     * survive. */
    int storage[4];
    RingBuffer rb;
    rb_init(&rb, storage, 4, sizeof(int));

    for (int i = 0; i < 100; i++) rb_push(&rb, &i);

    HXREQUIRE_EQ_INT(4, (int)rb_count(&rb));
    for (int i = 96; i < 100; i++) {
        int out;
        rb_pop(&rb, &out);
        HXREQUIRE_EQ_INT(i, out);
    }
}

/* ============================================================
 *  Reset
 * ============================================================ */

HXTEST(reset) {
    int storage[8];
    RingBuffer rb;
    rb_init(&rb, storage, 8, sizeof(int));

    for (int i = 0; i < 5; i++) rb_push(&rb, &i);
    rb_reset(&rb);

    HXREQUIRE(rb_empty(&rb));
    HXREQUIRE_EQ_INT(0, (int)rb_count(&rb));
}

/* ============================================================
 *  Different element types
 * ============================================================ */

HXTEST(byte_elements) {
    uint8_t storage[16];
    RingBuffer rb;
    rb_init(&rb, storage, 16, sizeof(uint8_t));

    for (uint8_t i = 0; i < 10; i++) rb_push(&rb, &i);
    HXREQUIRE_EQ_INT(10, (int)rb_count(&rb));

    for (uint8_t i = 0; i < 10; i++) {
        uint8_t out;
        rb_pop(&rb, &out);
        HXREQUIRE_EQ_INT(i, out);
    }
}

typedef struct { int a; int b; float c; } TestStruct;

HXTEST(struct_elements) {
    TestStruct storage[4];
    RingBuffer rb;
    rb_init(&rb, storage, 4, sizeof(TestStruct));

    TestStruct in = { 1, 2, 3.5f };
    rb_push(&rb, &in);

    TestStruct out = {0};
    HXREQUIRE_EQ_INT(1, rb_pop(&rb, &out));
    HXREQUIRE_EQ_INT(1, out.a);
    HXREQUIRE_EQ_INT(2, out.b);
    HXREQUIRE(out.c == 3.5f);
}

HXTEST(peek_at_offsets) {
    int storage[8];
    RingBuffer rb;
    rb_init(&rb, storage, 8, sizeof(int));
    for (int i = 0; i < 5; i++) rb_push(&rb, &i);

    int out;
    HXREQUIRE_EQ_INT(1, rb_peek_at(&rb, 0, &out));
    HXREQUIRE_EQ_INT(0, out);
    HXREQUIRE_EQ_INT(1, rb_peek_at(&rb, 2, &out));
    HXREQUIRE_EQ_INT(2, out);
    HXREQUIRE_EQ_INT(1, rb_peek_at(&rb, 4, &out));
    HXREQUIRE_EQ_INT(4, out);

    /* Out of range. */
    HXREQUIRE_EQ_INT(0, rb_peek_at(&rb, 5, &out));
    HXREQUIRE_EQ_INT(0, rb_peek_at(&rb, 100, &out));

    /* Count unchanged after peeks. */
    HXREQUIRE_EQ_INT(5, (int)rb_count(&rb));
}

HXTEST(peek_at_wraps_across_storage) {
    /* Force the tail to wrap around storage so peek_at has to handle
     * the modulo correctly. */
    int storage[4];
    RingBuffer rb;
    rb_init(&rb, storage, 4, sizeof(int));

    /* Fill, pop 2, then push 2 more so tail is at offset 2. */
    for (int i = 0; i < 4; i++) rb_push(&rb, &i);
    int dummy;
    rb_pop(&rb, &dummy);
    rb_pop(&rb, &dummy);
    int v1 = 100, v2 = 101;
    rb_push(&rb, &v1);
    rb_push(&rb, &v2);
    /* Now buffer holds [2, 3, 100, 101] starting at tail position 2,
     * wrapping around. */

    int out;
    HXREQUIRE_EQ_INT(1, rb_peek_at(&rb, 0, &out)); HXREQUIRE_EQ_INT(2, out);
    HXREQUIRE_EQ_INT(1, rb_peek_at(&rb, 1, &out)); HXREQUIRE_EQ_INT(3, out);
    HXREQUIRE_EQ_INT(1, rb_peek_at(&rb, 2, &out)); HXREQUIRE_EQ_INT(100, out);
    HXREQUIRE_EQ_INT(1, rb_peek_at(&rb, 3, &out)); HXREQUIRE_EQ_INT(101, out);
}

HXTESTS_MAIN()
