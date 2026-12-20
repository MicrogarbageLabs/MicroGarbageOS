/* Tests for stack.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "stack"
#include "hxtests.h"
#include "containers/stack.h"

#include <stdint.h>
#include <stdio.h>

/* ============================================================
 *  Init and basic state
 * ============================================================ */

HXTEST(init_empty) {
    int storage[8];
    Stack s;
    stack_init(&s, storage, 8, sizeof(int));

    HXREQUIRE(stack_empty(&s));
    HXREQUIRE(!stack_full(&s));
    HXREQUIRE_EQ_INT(0, (int)stack_count(&s));
}

HXTEST(pop_empty_returns_zero) {
    int storage[4];
    Stack s;
    stack_init(&s, storage, 4, sizeof(int));
    int out;
    HXREQUIRE_EQ_INT(0, stack_pop(&s, &out));
}

HXTEST(peek_empty_returns_zero) {
    int storage[4];
    Stack s;
    stack_init(&s, storage, 4, sizeof(int));
    int out;
    HXREQUIRE_EQ_INT(0, stack_peek(&s, &out));
}

/* ============================================================
 *  Push and pop — LIFO ordering
 * ============================================================ */

HXTEST(push_pop_one) {
    int storage[4];
    Stack s;
    stack_init(&s, storage, 4, sizeof(int));

    int in = 42, out = 0;
    HXREQUIRE_EQ_INT(1, stack_push(&s, &in));
    HXREQUIRE_EQ_INT(1, (int)stack_count(&s));
    HXREQUIRE(!stack_empty(&s));

    HXREQUIRE_EQ_INT(1, stack_pop(&s, &out));
    HXREQUIRE_EQ_INT(42, out);
    HXREQUIRE(stack_empty(&s));
}

HXTEST(lifo_ordering) {
    int storage[8];
    Stack s;
    stack_init(&s, storage, 8, sizeof(int));

    /* Push 0, 1, 2, 3, 4 — pop in reverse */
    for (int i = 0; i < 5; i++) stack_push(&s, &i);
    HXREQUIRE_EQ_INT(5, (int)stack_count(&s));

    for (int i = 4; i >= 0; i--) {
        int out;
        HXREQUIRE_EQ_INT(1, stack_pop(&s, &out));
        HXREQUIRE_EQ_INT(i, out);
    }
    HXREQUIRE(stack_empty(&s));
}

HXTEST(peek_does_not_consume) {
    int storage[4];
    Stack s;
    stack_init(&s, storage, 4, sizeof(int));

    int a = 1, b = 2, out = 0;
    stack_push(&s, &a);
    stack_push(&s, &b);

    HXREQUIRE_EQ_INT(1, stack_peek(&s, &out));
    HXREQUIRE_EQ_INT(2, out);   /* sees top */
    HXREQUIRE_EQ_INT(2, (int)stack_count(&s));   /* didn't consume */

    out = 0;
    HXREQUIRE_EQ_INT(1, stack_pop(&s, &out));
    HXREQUIRE_EQ_INT(2, out);   /* same value pops */
}

/* ============================================================
 *  Reject-on-full
 * ============================================================ */

HXTEST(push_rejects_when_full) {
    int storage[3];
    Stack s;
    stack_init(&s, storage, 3, sizeof(int));

    for (int i = 0; i < 3; i++) {
        HXREQUIRE_EQ_INT(1, stack_push(&s, &i));
    }
    HXREQUIRE(stack_full(&s));

    int extra = 99;
    HXREQUIRE_EQ_INT(0, stack_push(&s, &extra));
    HXREQUIRE_EQ_INT(3, (int)stack_count(&s));   /* unchanged */

    /* The original three are still there in LIFO order. */
    int out;
    stack_pop(&s, &out); HXREQUIRE_EQ_INT(2, out);
    stack_pop(&s, &out); HXREQUIRE_EQ_INT(1, out);
    stack_pop(&s, &out); HXREQUIRE_EQ_INT(0, out);
}

HXTEST(push_succeeds_after_pop) {
    int storage[2];
    Stack s;
    stack_init(&s, storage, 2, sizeof(int));

    int a = 1, b = 2;
    stack_push(&s, &a);
    stack_push(&s, &b);
    HXREQUIRE(stack_full(&s));

    int c = 3;
    HXREQUIRE_EQ_INT(0, stack_push(&s, &c));   /* still full, rejects */

    int out;
    stack_pop(&s, &out);                    /* makes room */
    HXREQUIRE_EQ_INT(1, stack_push(&s, &c));   /* succeeds */
}

/* ============================================================
 *  Reset and reuse
 * ============================================================ */

HXTEST(reset) {
    int storage[8];
    Stack s;
    stack_init(&s, storage, 8, sizeof(int));

    for (int i = 0; i < 5; i++) stack_push(&s, &i);
    stack_reset(&s);

    HXREQUIRE(stack_empty(&s));
    HXREQUIRE_EQ_INT(0, (int)stack_count(&s));

    /* After reset, can push fresh items. */
    int x = 77;
    stack_push(&s, &x);
    int out;
    stack_pop(&s, &out);
    HXREQUIRE_EQ_INT(77, out);
}

/* ============================================================
 *  Different element types
 * ============================================================ */

HXTEST(byte_elements) {
    uint8_t storage[16];
    Stack s;
    stack_init(&s, storage, 16, sizeof(uint8_t));

    for (uint8_t i = 0; i < 10; i++) stack_push(&s, &i);
    for (uint8_t i = 9; i != UINT8_MAX; i--) {  /* count down through 0 */
        uint8_t out;
        stack_pop(&s, &out);
        HXREQUIRE_EQ_INT(i, out);
        if (i == 0) break;
    }
}

typedef struct { int a; int b; float c; } TestStruct;

HXTEST(struct_elements) {
    TestStruct storage[4];
    Stack s;
    stack_init(&s, storage, 4, sizeof(TestStruct));

    TestStruct in = { 1, 2, 3.5f };
    stack_push(&s, &in);

    TestStruct out = {0};
    HXREQUIRE_EQ_INT(1, stack_pop(&s, &out));
    HXREQUIRE_EQ_INT(1, out.a);
    HXREQUIRE_EQ_INT(2, out.b);
    HXREQUIRE(out.c == 3.5f);
}

HXTESTS_MAIN()
