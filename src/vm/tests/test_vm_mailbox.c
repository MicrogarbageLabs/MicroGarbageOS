/* Tests for vm_mailbox.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "vm_mailbox"
#include "hxtests.h"
#include "vm/vm_mailbox.h"

#include <stdint.h>
#include <string.h>
#include <stdio.h>

/* Helper: a 32-byte payload struct. Sized to match the typical
 * default slot size; tests can use this directly. */
typedef struct {
    uint32_t kind;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t arg2;
    uint8_t  data[16];
} TestMsg;

/* ============================================================
 *  Init and basic state
 * ============================================================ */

HXTEST(init_basic) {
    VmMailbox m;
    /* Storage for 4 slots of 32-byte payloads = (32 + 2) * 4 = 136 bytes */
    uint8_t storage[(32 + 2) * 4];
    VmMailboxResult r = vm_mailbox_init(&m, storage, 32, 4);
    HXREQUIRE_EQ_INT(VM_MBOX_OK, r);
    HXREQUIRE_EQ_INT(32, m.slot_size);
    HXREQUIRE_EQ_INT(4, m.depth);
    HXREQUIRE_EQ_INT(0, (int)m.sends_accepted);
    HXREQUIRE_EQ_INT(0, (int)m.recvs);
    HXREQUIRE(vm_mailbox_empty(&m));
    HXREQUIRE(!vm_mailbox_full(&m));
}

HXTEST(init_rejects_null_handle) {
    uint8_t storage[64];
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_INVALID_ARG, vm_mailbox_init(NULL, storage, 16, 4));
}

HXTEST(init_rejects_null_storage) {
    VmMailbox m;
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_INVALID_ARG, vm_mailbox_init(&m, NULL, 16, 4));
}

HXTEST(init_rejects_zero_slot_size) {
    VmMailbox m;
    uint8_t storage[64];
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_INVALID_ARG, vm_mailbox_init(&m, storage, 0, 4));
}

HXTEST(init_rejects_zero_depth) {
    VmMailbox m;
    uint8_t storage[64];
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_INVALID_ARG, vm_mailbox_init(&m, storage, 16, 0));
}

HXTEST(init_rejects_oversized_slot) {
    VmMailbox m;
    uint8_t storage[64];
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_INVALID_ARG, vm_mailbox_init(&m, storage,
                                  VM_MAILBOX_MAX_SLOT_SIZE + 1, 1));
}

HXTEST(required_storage_helper) {
    /* 16 bytes payload + 2 bytes overhead = 18 per slot, × 8 = 144 */
    HXREQUIRE_EQ_INT(144, (int)vm_mailbox_required_storage_bytes(16, 8));

    /* Edge cases — zero anything returns zero. */
    HXREQUIRE_EQ_INT(0, (int)vm_mailbox_required_storage_bytes(0, 8));
    HXREQUIRE_EQ_INT(0, (int)vm_mailbox_required_storage_bytes(16, 0));

    /* Oversized — returns zero. */
    HXREQUIRE_EQ_INT(0, (int)vm_mailbox_required_storage_bytes(
                         VM_MAILBOX_MAX_SLOT_SIZE + 1, 1));
}

/* ============================================================
 *  Whitelist
 * ============================================================ */

HXTEST(whitelist_default_empty) {
    VmMailbox m;
    uint8_t storage[64];
    vm_mailbox_init(&m, storage, 16, 2);

    /* No senders allowed by default. */
    HXREQUIRE(!vm_mailbox_whitelist_check(&m, 0));
    HXREQUIRE(!vm_mailbox_whitelist_check(&m, 1));
    HXREQUIRE(!vm_mailbox_whitelist_check(&m, 31));
}

HXTEST(whitelist_set_and_check) {
    VmMailbox m;
    uint8_t storage[64];
    vm_mailbox_init(&m, storage, 16, 2);

    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_whitelist_set(&m, 3));
    HXREQUIRE(vm_mailbox_whitelist_check(&m, 3));
    HXREQUIRE(!vm_mailbox_whitelist_check(&m, 4));
    HXREQUIRE(!vm_mailbox_whitelist_check(&m, 2));
}

HXTEST(whitelist_clear) {
    VmMailbox m;
    uint8_t storage[64];
    vm_mailbox_init(&m, storage, 16, 2);

    vm_mailbox_whitelist_set(&m, 5);
    HXREQUIRE(vm_mailbox_whitelist_check(&m, 5));

    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_whitelist_clear(&m, 5));
    HXREQUIRE(!vm_mailbox_whitelist_check(&m, 5));
}

HXTEST(whitelist_set_all_and_clear_all) {
    VmMailbox m;
    uint8_t storage[64];
    vm_mailbox_init(&m, storage, 16, 2);

    vm_mailbox_whitelist_set_all(&m);
    HXREQUIRE(vm_mailbox_whitelist_check(&m, 0));
    HXREQUIRE(vm_mailbox_whitelist_check(&m, 7));
    HXREQUIRE(vm_mailbox_whitelist_check(&m, VM_MAILBOX_WHITELIST_BITS - 1));

    vm_mailbox_whitelist_clear_all(&m);
    HXREQUIRE(!vm_mailbox_whitelist_check(&m, 0));
    HXREQUIRE(!vm_mailbox_whitelist_check(&m, 7));
}

HXTEST(whitelist_rejects_out_of_range_id) {
    VmMailbox m;
    uint8_t storage[64];
    vm_mailbox_init(&m, storage, 16, 2);

    HXREQUIRE_EQ_INT(VM_MBOX_ERR_BAD_VM_ID, vm_mailbox_whitelist_set(&m, VM_MAILBOX_WHITELIST_BITS));
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_BAD_VM_ID, vm_mailbox_whitelist_set(&m, 65535));
}

HXTEST(whitelist_self_allowed) {
    /* A VM can whitelist its own ID for self-messaging. */
    VmMailbox m;
    uint8_t storage[64];
    vm_mailbox_init(&m, storage, 16, 2);

    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_whitelist_set(&m, 7));
    HXREQUIRE(vm_mailbox_whitelist_check(&m, 7));
}

/* ============================================================
 *  Send and receive — happy path
 * ============================================================ */

HXTEST(send_recv_round_trip) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(sizeof(TestMsg), 4)];
    vm_mailbox_init(&m, storage, sizeof(TestMsg), 4);
    vm_mailbox_whitelist_set(&m, 1);

    TestMsg sent = { .kind = 42, .arg0 = 100, .arg1 = 200, .arg2 = 300 };
    memcpy(sent.data, "hello, mailbox!", 16);

    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 1, &sent, sizeof(TestMsg)));
    HXREQUIRE_EQ_INT(1, (int)m.sends_accepted);
    HXREQUIRE_EQ_INT(1, (int)vm_mailbox_count(&m));

    TestMsg got = {0};
    uint16_t sender = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, &got, &sender));
    HXREQUIRE_EQ_INT(1, sender);
    HXREQUIRE_EQ_INT(42, (int)got.kind);
    HXREQUIRE_EQ_INT(100, (int)got.arg0);
    HXREQUIRE_EQ_INT(200, (int)got.arg1);
    HXREQUIRE_EQ_INT(300, (int)got.arg2);
    HXREQUIRE(memcmp(got.data, "hello, mailbox!", 16) == 0);
    HXREQUIRE_EQ_INT(1, (int)m.recvs);
    HXREQUIRE(vm_mailbox_empty(&m));
}

HXTEST(send_fifo_ordering) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 8)];
    vm_mailbox_init(&m, storage, 4, 8);
    vm_mailbox_whitelist_set_all(&m);

    /* Send three messages from three different senders. */
    uint32_t p;
    p = 0xAAAA1111; HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 1, &p, 4));
    p = 0xBBBB2222; HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 2, &p, 4));
    p = 0xCCCC3333; HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 3, &p, 4));

    /* Recv in send order. */
    uint32_t got = 0;
    uint16_t sender = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, &got, &sender));
    HXREQUIRE_EQ_INT(1, sender);
    HXREQUIRE_EQ_INT((int)0xAAAA1111, (int)got);
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, &got, &sender));
    HXREQUIRE_EQ_INT(2, sender);
    HXREQUIRE_EQ_INT((int)0xBBBB2222, (int)got);
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, &got, &sender));
    HXREQUIRE_EQ_INT(3, sender);
    HXREQUIRE_EQ_INT((int)0xCCCC3333, (int)got);
}

HXTEST(recv_with_null_sender_ok) {
    /* Caller may pass NULL for out_sender if they don't care. */
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);
    vm_mailbox_whitelist_set(&m, 1);

    uint32_t sent = 0xDEADBEEF;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 1, &sent, 4));

    uint32_t got = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, &got, NULL));
    HXREQUIRE_EQ_INT((int)0xDEADBEEF, (int)got);
}

/* ============================================================
 *  Send — error paths
 * ============================================================ */

HXTEST(send_rejected_not_whitelisted) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);
    /* Whitelist VM 1 only. */
    vm_mailbox_whitelist_set(&m, 1);

    uint32_t p = 0xCAFEBABE;
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_NOT_WHITELISTED, vm_mailbox_send(&m, 2, &p, 4));
    HXREQUIRE_EQ_INT(1, (int)m.sends_rejected_perm);
    HXREQUIRE_EQ_INT(0, (int)m.sends_accepted);
    HXREQUIRE(vm_mailbox_empty(&m));
}

HXTEST(send_rejected_full) {
    VmMailbox m;
    /* Depth 2 — fill it. */
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);
    vm_mailbox_whitelist_set(&m, 1);

    uint32_t p = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 1, &p, 4));
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 1, &p, 4));
    HXREQUIRE(vm_mailbox_full(&m));

    /* Third send rejected. */
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_FULL, vm_mailbox_send(&m, 1, &p, 4));
    HXREQUIRE_EQ_INT(1, (int)m.sends_rejected_full);
    HXREQUIRE_EQ_INT(2, (int)m.sends_accepted);
}

HXTEST(send_rejected_wrong_size) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(16, 2)];
    vm_mailbox_init(&m, storage, 16, 2);
    vm_mailbox_whitelist_set(&m, 1);

    uint8_t payload[16] = {0};
    /* Mismatched size: should reject with INVALID_ARG. */
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_INVALID_ARG, vm_mailbox_send(&m, 1, payload, 8));
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_INVALID_ARG, vm_mailbox_send(&m, 1, payload, 32));
}

HXTEST(send_rejected_bad_vm_id) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);
    vm_mailbox_whitelist_set_all(&m);

    uint32_t p = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_BAD_VM_ID, vm_mailbox_send(&m, VM_MAILBOX_WHITELIST_BITS, &p, 4));
}

HXTEST(send_rejected_null_payload) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);
    vm_mailbox_whitelist_set(&m, 1);

    HXREQUIRE_EQ_INT(VM_MBOX_ERR_INVALID_ARG, vm_mailbox_send(&m, 1, NULL, 4));
}

/* ============================================================
 *  Recv — error paths
 * ============================================================ */

HXTEST(recv_empty) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);

    uint32_t got = 0;
    uint16_t sender = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_EMPTY, vm_mailbox_recv(&m, &got, &sender));
    HXREQUIRE_EQ_INT(0, (int)m.recvs);
}

HXTEST(recv_rejects_null_payload) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);
    vm_mailbox_whitelist_set(&m, 1);

    uint32_t p = 1;
    vm_mailbox_send(&m, 1, &p, 4);

    uint16_t sender = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_INVALID_ARG, vm_mailbox_recv(&m, NULL, &sender));
    /* Message was not consumed. */
    HXREQUIRE_EQ_INT(1, (int)vm_mailbox_count(&m));
}

/* ============================================================
 *  Peek
 * ============================================================ */

HXTEST(peek_does_not_consume) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);
    vm_mailbox_whitelist_set(&m, 5);

    uint32_t sent = 0x12345678;
    vm_mailbox_send(&m, 5, &sent, 4);

    uint32_t peeked = 0;
    uint16_t peeker_sender = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_peek(&m, &peeked, &peeker_sender));
    HXREQUIRE_EQ_INT((int)0x12345678, (int)peeked);
    HXREQUIRE_EQ_INT(5, peeker_sender);

    /* Still queued — peek didn't consume. */
    HXREQUIRE_EQ_INT(1, (int)vm_mailbox_count(&m));
    /* peek did NOT bump recvs. */
    HXREQUIRE_EQ_INT(0, (int)m.recvs);

    /* Subsequent recv returns the same message. */
    uint32_t got = 0;
    uint16_t got_sender = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, &got, &got_sender));
    HXREQUIRE_EQ_INT((int)0x12345678, (int)got);
    HXREQUIRE_EQ_INT(5, got_sender);
}

HXTEST(peek_empty) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);

    uint32_t got = 0;
    uint16_t sender = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_ERR_EMPTY, vm_mailbox_peek(&m, &got, &sender));
}

HXTEST(peek_with_null_buffers) {
    /* Both buffers nullable — caller might just want existence check. */
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);
    vm_mailbox_whitelist_set(&m, 3);

    uint32_t p = 0xFEEDFACE;
    vm_mailbox_send(&m, 3, &p, 4);

    /* Just check it's present and from whom, ignoring payload. */
    uint16_t sender = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_peek(&m, NULL, &sender));
    HXREQUIRE_EQ_INT(3, sender);

    /* Or just check existence. */
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_peek(&m, NULL, NULL));
}

/* ============================================================
 *  Reset
 * ============================================================ */

HXTEST(reset_drops_messages) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 4)];
    vm_mailbox_init(&m, storage, 4, 4);
    vm_mailbox_whitelist_set(&m, 1);

    uint32_t p = 0;
    vm_mailbox_send(&m, 1, &p, 4);
    vm_mailbox_send(&m, 1, &p, 4);
    HXREQUIRE_EQ_INT(2, (int)vm_mailbox_count(&m));

    vm_mailbox_reset(&m);
    HXREQUIRE_EQ_INT(0, (int)vm_mailbox_count(&m));
    HXREQUIRE(vm_mailbox_empty(&m));
}

HXTEST(reset_preserves_whitelist) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);
    vm_mailbox_whitelist_set(&m, 7);

    vm_mailbox_reset(&m);
    /* Whitelist should still grant VM 7. */
    HXREQUIRE(vm_mailbox_whitelist_check(&m, 7));
}

/* ============================================================
 *  Sender ID round-trips correctly across all valid IDs
 * ============================================================ */

HXTEST(sender_id_round_trip) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 4)];
    vm_mailbox_init(&m, storage, 4, 4);
    vm_mailbox_whitelist_set_all(&m);

    /* Send from a handful of different IDs and check each one
     * round-trips. */
    uint16_t test_ids[] = { 0, 1, 7, 31, VM_MAILBOX_WHITELIST_BITS - 1 };
    size_t n = sizeof(test_ids) / sizeof(test_ids[0]);

    for (size_t i = 0; i < n; i++) {
        uint32_t p = 0xA5A50000u | test_ids[i];
        HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, test_ids[i], &p, 4));

        uint32_t got = 0;
        uint16_t sender = 0xFFFF;
        HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, &got, &sender));
        HXREQUIRE_EQ_INT(test_ids[i], sender);
        HXREQUIRE_EQ_INT((int)(0xA5A50000u | test_ids[i]), (int)got);
    }
}

/* ============================================================
 *  Mixed payload sizes — small (1-byte) and larger (256-byte)
 * ============================================================ */

HXTEST(small_payload_one_byte) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(1, 4)];
    vm_mailbox_init(&m, storage, 1, 4);
    vm_mailbox_whitelist_set(&m, 1);

    uint8_t in = 0x77, out = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 1, &in, 1));
    uint16_t sender = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, &out, &sender));
    HXREQUIRE_EQ_INT(0x77, out);
    HXREQUIRE_EQ_INT(1, sender);
}

HXTEST(large_payload_256_bytes) {
    VmMailbox m;
    uint8_t storage[vm_mailbox_required_storage_bytes(256, 2)];
    vm_mailbox_init(&m, storage, 256, 2);
    vm_mailbox_whitelist_set(&m, 4);

    uint8_t in[256];
    for (int i = 0; i < 256; i++) in[i] = (uint8_t)(i ^ 0x5A);

    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 4, in, 256));

    uint8_t out[256] = {0};
    uint16_t sender = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, out, &sender));
    HXREQUIRE_EQ_INT(4, sender);
    HXREQUIRE(memcmp(in, out, 256) == 0);
}

/* ============================================================
 *  Send-after-pop succeeds (refill cycle works correctly)
 * ============================================================ */

HXTEST(send_after_pop_cycles) {
    VmMailbox m;
    /* Depth 2 — small enough to exercise wraparound */
    uint8_t storage[vm_mailbox_required_storage_bytes(4, 2)];
    vm_mailbox_init(&m, storage, 4, 2);
    vm_mailbox_whitelist_set_all(&m);

    /* Push two, pop one, push one (wrap), pop one, push two, etc. */
    for (int cycle = 0; cycle < 10; cycle++) {
        uint32_t a = 0xA0000000u | (uint32_t)cycle;
        uint32_t b = 0xB0000000u | (uint32_t)cycle;

        HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 1, &a, 4));
        HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 2, &b, 4));
        HXREQUIRE(vm_mailbox_full(&m));

        uint32_t got;
        uint16_t sender;
        HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, &got, &sender));
        HXREQUIRE_EQ_INT(1, sender);
        HXREQUIRE_EQ_INT((int)(0xA0000000u | (uint32_t)cycle), (int)got);

        HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, &got, &sender));
        HXREQUIRE_EQ_INT(2, sender);
        HXREQUIRE_EQ_INT((int)(0xB0000000u | (uint32_t)cycle), (int)got);

        HXREQUIRE(vm_mailbox_empty(&m));
    }
}

/* ============================================================
 *  Locker seam (single-threaded API behavior; the multithreaded
 *  TSan proof lives in docs/reference/)
 * ============================================================ */

static int g_lock_calls, g_unlock_calls;
static uintptr_t counting_lock(void *ctx)              { (void)ctx; g_lock_calls++; return 0x5A; }
static void      counting_unlock(void *ctx, uintptr_t s){ (void)ctx; g_unlock_calls++; HXREQUIRE_EQ_INT(0x5A, (int)s); }

HXTEST(locker_invoked_balanced) {
    VmMailbox m;
    uint8_t storage[(16 + 2) * 4];
    vm_mailbox_init(&m, storage, 16, 4);
    vm_mailbox_whitelist_set(&m, 1);   /* one lock/unlock pair */

    g_lock_calls = g_unlock_calls = 0;
    VmMailboxLocker lk = { counting_lock, counting_unlock, NULL };
    vm_mailbox_set_locker(&m, lk);

    uint8_t payload[16] = {0};
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 1, payload, 16));   /* lock/unlock */
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, payload, NULL));    /* lock/unlock */

    /* Every guarded mutator takes exactly one lock and one unlock. */
    HXREQUIRE_EQ_INT(g_lock_calls, g_unlock_calls);
    HXREQUIRE(g_lock_calls >= 2);   /* at least the send + recv above */
}

HXTEST(locker_null_fallback) {
    VmMailbox m;
    uint8_t storage[(16 + 2) * 4];
    vm_mailbox_init(&m, storage, 16, 4);

    /* A locker with NULL fn pointers must fall back to the no-op locker
     * (not crash on the next mutator). */
    VmMailboxLocker bad = { NULL, NULL, NULL };
    vm_mailbox_set_locker(&m, bad);

    vm_mailbox_whitelist_set(&m, 1);
    uint8_t payload[16] = {0};
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 1, payload, 16));
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, payload, NULL));
}

HXTEST(locker_default_is_noop) {
    /* A mailbox that never calls set_locker behaves exactly as before the
     * seam existed: all mutators work with the implicit null locker. */
    VmMailbox m;
    uint8_t storage[(16 + 2) * 4];
    vm_mailbox_init(&m, storage, 16, 4);
    vm_mailbox_whitelist_set(&m, 2);
    uint8_t payload[16]; memset(payload, 0xCD, sizeof payload);
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_send(&m, 2, payload, 16));
    uint16_t snd = 0;
    HXREQUIRE_EQ_INT(VM_MBOX_OK, vm_mailbox_recv(&m, payload, &snd));
    HXREQUIRE_EQ_INT(2, snd);
}

/* ============================================================
 *  Test runner
 * ============================================================ */

HXTESTS_MAIN()
