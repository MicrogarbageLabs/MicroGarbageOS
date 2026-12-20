/* Tests for fifo_queue.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "fifo_queue"
#include "hxtests.h"
#include "containers/fifo_queue.h"

#include <stdint.h>
#include <stdio.h>

/* ============================================================
 *  Basic ops
 * ============================================================ */

HXTEST(init_empty) {
    int storage[8];
    FifoQueue f;
    fifo_init(&f, storage, 8, sizeof(int));
    HXREQUIRE(fifo_empty(&f));
    HXREQUIRE(!fifo_full(&f));
    HXREQUIRE_EQ_INT(0, (int)fifo_count(&f));
}

HXTEST(push_pop) {
    int storage[4];
    FifoQueue f;
    fifo_init(&f, storage, 4, sizeof(int));

    int in = 7, out = 0;
    HXREQUIRE_EQ_INT(1, fifo_push(&f, &in));
    HXREQUIRE_EQ_INT(1, fifo_pop(&f, &out));
    HXREQUIRE_EQ_INT(7, out);
}

HXTEST(fifo_ordering) {
    int storage[8];
    FifoQueue f;
    fifo_init(&f, storage, 8, sizeof(int));

    for (int i = 0; i < 5; i++) fifo_push(&f, &i);
    for (int i = 0; i < 5; i++) {
        int out;
        fifo_pop(&f, &out);
        HXREQUIRE_EQ_INT(i, out);
    }
}

/* ============================================================
 *  Reject-on-full — the FIFO's defining behavior
 * ============================================================ */

HXTEST(push_rejects_when_full) {
    int storage[4];
    FifoQueue f;
    fifo_init(&f, storage, 4, sizeof(int));

    /* Fill it */
    for (int i = 0; i < 4; i++) {
        HXREQUIRE_EQ_INT(1, fifo_push(&f, &i));
    }
    HXREQUIRE(fifo_full(&f));

    /* Fifth push must fail */
    int extra = 999;
    HXREQUIRE_EQ_INT(0, fifo_push(&f, &extra));
    HXREQUIRE_EQ_INT(4, (int)fifo_count(&f));

    /* The original four are still there in order */
    for (int i = 0; i < 4; i++) {
        int out;
        fifo_pop(&f, &out);
        HXREQUIRE_EQ_INT(i, out);
    }
}

HXTEST(push_succeeds_after_pop) {
    int storage[2];
    FifoQueue f;
    fifo_init(&f, storage, 2, sizeof(int));

    int a = 1, b = 2;
    fifo_push(&f, &a);
    fifo_push(&f, &b);
    HXREQUIRE(fifo_full(&f));

    int c = 3;
    HXREQUIRE_EQ_INT(0, fifo_push(&f, &c));   /* still full, rejects */

    int out;
    fifo_pop(&f, &out);                    /* now has room */
    HXREQUIRE_EQ_INT(1, fifo_push(&f, &c));   /* succeeds */
    HXREQUIRE(fifo_full(&f));
}

/* ============================================================
 *  Pop and peek on empty
 * ============================================================ */

HXTEST(pop_empty) {
    int storage[4];
    FifoQueue f;
    fifo_init(&f, storage, 4, sizeof(int));
    int out;
    HXREQUIRE_EQ_INT(0, fifo_pop(&f, &out));
}

HXTEST(peek) {
    int storage[4];
    FifoQueue f;
    fifo_init(&f, storage, 4, sizeof(int));

    int in = 55, out = 0;
    fifo_push(&f, &in);
    HXREQUIRE_EQ_INT(1, fifo_peek(&f, &out));
    HXREQUIRE_EQ_INT(55, out);
    HXREQUIRE_EQ_INT(1, (int)fifo_count(&f));   /* peek didn't consume */
}

HXTEST(reset) {
    int storage[4];
    FifoQueue f;
    fifo_init(&f, storage, 4, sizeof(int));

    for (int i = 0; i < 4; i++) fifo_push(&f, &i);
    fifo_reset(&f);
    HXREQUIRE(fifo_empty(&f));
}

HXTESTS_MAIN()
