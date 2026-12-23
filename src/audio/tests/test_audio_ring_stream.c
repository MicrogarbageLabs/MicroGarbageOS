/* ============================================================
 *  test_audio_ring_stream.c — the push-fed ring source
 *
 *  Push and read, silence on underrun, the short read at eof, a full
 *  ring's backpressure, and the external clock: values past 32 bits,
 *  reset leaving it alone, and a writer thread racing a reader. The
 *  clock is kept in 32-bit halves (Cortex-M has no 64-bit atomics), so
 *  the race checks that no read ever sees one half of a value with the
 *  other half of another.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "audio_ring_stream"
#include "hxtests.h"
#include "audio/audio_ring_stream.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* CHECK(cond, why): a check that keeps going; why shows in its failure. */
#define CHECK(cond, why) HXCHECK((cond) && (why))

static AudioRingStream *new_stream(void) {
    AudioRingStream *s = calloc(1, sizeof *s);   /* 128 KB: not on the stack */
    audio_ring_stream_reset(s);
    return s;
}

HXTEST(push_then_read_in_order) {
    AudioRingStream *s = new_stream();
    HXREQUIRE(s != NULL);
    int16_t in[200], out[200];
    for (int i = 0; i < 200; i++) in[i] = (int16_t)(i * 3 - 100);
    CHECK(audio_ring_stream_push(s, in, 100) == 100, "pushed 100 frames");
    CHECK(audio_ring_stream_avail(s) == 100, "100 frames waiting");
    CHECK(audio_ring_stream_read(s, 0, out, 60, 0) == 60, "read 60");
    CHECK(audio_ring_stream_read(s, 0, out + 120, 40, 0) == 40, "read the other 40");
    CHECK(memcmp(in, out, sizeof in) == 0, "frames come out as they went in");
    CHECK(audio_ring_stream_avail(s) == 0, "empty again");
    free(s);
}

HXTEST(underrun_pads_silence_until_eof) {
    AudioRingStream *s = new_stream();
    HXREQUIRE(s != NULL);
    int16_t in[20], out[40];
    for (int i = 0; i < 20; i++) in[i] = 7;
    audio_ring_stream_push(s, in, 10);
    memset(out, 0x55, sizeof out);
    CHECK(audio_ring_stream_read(s, 0, out, 20, 0) == 20, "a short ring still fills the request");
    CHECK(out[19] == 7 && out[20] == 0 && out[39] == 0, "the rest is silence");
    CHECK(audio_ring_stream_underruns(s) == 1, "one underrun counted");

    audio_ring_stream_push(s, in, 10);
    audio_ring_stream_set_eof(s);
    CHECK(audio_ring_stream_read(s, 0, out, 20, 0) == 10, "at eof only what's left");
    CHECK(audio_ring_stream_underruns(s) == 1, "and no underrun");
    free(s);
}

HXTEST(full_ring_takes_only_what_fits) {
    AudioRingStream *s = new_stream();
    HXREQUIRE(s != NULL);
    int16_t *in = calloc(AUDIO_RING_STREAM_FRAMES * 2, sizeof *in);
    HXREQUIRE(in != NULL);
    CHECK(audio_ring_stream_push(s, in, AUDIO_RING_STREAM_FRAMES - 5) == AUDIO_RING_STREAM_FRAMES - 5, "nearly full");
    CHECK(audio_ring_stream_free(s) == 5, "5 frames free");
    CHECK(audio_ring_stream_push(s, in, 20) == 5, "only 5 more fit");
    CHECK(audio_ring_stream_push(s, in, 1) == 0, "then none");
    free(in);
    free(s);
}

HXTEST(external_clock_holds_64_bits_and_survives_reset) {
    AudioRingStream *s = new_stream();
    HXREQUIRE(s != NULL);
    CHECK(audio_ring_stream_external_clock(s) == 0, "0 before it's set");
    const uint64_t vals[] = { 1, 0xFFFFFFFFull, 0x100000000ull, 0x123456789ABCDEF0ull, UINT64_MAX };
    for (size_t i = 0; i < sizeof vals / sizeof vals[0]; i++) {
        audio_ring_stream_set_external_clock(s, vals[i]);
        CHECK(audio_ring_stream_external_clock(s) == vals[i], "reads back what was set");
    }
    audio_ring_stream_set_external_clock(s, 0x500000003ull);
    audio_ring_stream_reset(s);
    CHECK(audio_ring_stream_external_clock(s) == 0x500000003ull, "reset leaves the clock alone");
    CHECK(audio_ring_stream_external_clock(NULL) == 0, "NULL reads 0");
    free(s);
}

/* The writer sets k * 0x100000001 for k = 1, 2, ...: both halves equal k,
 * so a torn read shows as halves that differ. */
#define CLOCK_WRITES 2000000u

typedef struct {
    AudioRingStream *s;
    atomic_bool      done;
} ClockRace;

static void *clock_writer(void *arg) {
    ClockRace *race = arg;
    for (uint64_t k = 1; k <= CLOCK_WRITES; k++)
        audio_ring_stream_set_external_clock(race->s, k * 0x100000001ull);
    atomic_store_explicit(&race->done, true, memory_order_release);
    return NULL;
}

static void check_clock(uint64_t v, uint64_t *last, uint64_t *torn, uint64_t *backwards) {
    if ((uint32_t)v != (uint32_t)(v >> 32)) (*torn)++;
    if (v < *last) (*backwards)++;
    *last = v;
}

HXTEST(external_clock_is_never_torn_under_a_racing_writer) {
    ClockRace race = { new_stream(), false };
    HXREQUIRE(race.s != NULL);
    pthread_t t;
    HXREQUIRE(pthread_create(&t, NULL, clock_writer, &race) == 0);
    uint64_t last = 0, torn = 0, backwards = 0, reads = 0;
    /* Read until the writer is done (not until its last value shows up,
     * which a broken clock might never show). */
    while (!atomic_load_explicit(&race.done, memory_order_acquire)) {
        check_clock(audio_ring_stream_external_clock(race.s), &last, &torn, &backwards);
        reads++;
    }
    pthread_join(t, NULL);
    uint64_t final = audio_ring_stream_external_clock(race.s);
    check_clock(final, &last, &torn, &backwards);
    CHECK(torn == 0, "no read mixes two values' halves");
    CHECK(backwards == 0, "the clock never reads backwards");
    CHECK(final == CLOCK_WRITES * 0x100000001ull, "the last value written is the one read after");
    CHECK(reads > 0, "the reader ran while the writer did");
    free(race.s);
}

HXTESTS_MAIN()
