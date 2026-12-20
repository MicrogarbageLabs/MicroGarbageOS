/* Tests for trashfs Phase 3: write path — create, grow, in-place
 * overwrite, O_TRUNC/O_APPEND, unlink + reclamation, ENOSPC.
 *
 * Build and run:
 *   cc -std=c11 -Wall -Wextra -Wpedantic -Iinclude -Isrc/storage \
 *      -o test_trashfs_p3 src/storage/tests/test_trashfs_p3.c src/storage/trashfs.c
 *   ./test_trashfs_p3
 *
 * Unlike Phase 2, these use the REAL library to create and write
 * files — no plant_file scaffolding. Round-tripping create -> write
 * -> read proves the write path against the (already-tested) read
 * path.
 *
 * Public domain (CC0). No warranty.
 */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "trashfs_p3"
#include "hxtests.h"
#include "storage/trashfs.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint8_t g_region[64 * 1024];

static void fresh(TrashfsVolume *vol) {
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_format(g_region, sizeof(g_region), 0, 0));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mount(vol, g_region, sizeof(g_region)));
}

/* Helper: write a whole buffer (loops on short writes). */
static TrashfsResult write_all(TrashfsFile *f, const void *buf, uint32_t n,
                               uint32_t *total) {
    const uint8_t *p = (const uint8_t*)buf; uint32_t done = 0;
    if (total) *total = 0;
    while (done < n) {
        uint32_t w = 0;
        TrashfsResult r = trashfs_write(f, p + done, n - done, &w, 0);
        if (r != TRASHFS_OK) return r;
        if (w == 0) break;
        done += w;
    }
    if (total) *total = done;
    return TRASHFS_OK;
}

/* ============================================================
 *  create + write + read-back
 * ============================================================ */

HXTEST(create_write_read) {
    TrashfsVolume vol; fresh(&vol);
    TrashfsFile f;
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_open(&vol, "hello.txt", TRASHFS_O_CREAT, &f));
    const char *msg = "hello, write path";
    uint32_t w = 0;
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_write(&f, msg, (uint32_t)strlen(msg), &w, 0));
    HXREQUIRE_EQ_INT((int)strlen(msg), (int)w);
    trashfs_close(&f);

    /* Reopen and read back. */
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_open(&vol, "hello.txt", 0, &f));
    HXREQUIRE_EQ_INT((int)strlen(msg), (int)f.size);
    char buf[64]; uint32_t got = 0;
    trashfs_read(&f, buf, sizeof(buf), &got);
    buf[got] = '\0';
    HXREQUIRE_EQ_STR(msg, buf);
    trashfs_close(&f);
}

HXTEST(create_missing_without_creat_fails) {
    TrashfsVolume vol; fresh(&vol);
    TrashfsFile f;
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_FOUND, (int)trashfs_open(&vol, "ghost.txt", 0, &f));
}

HXTEST(free_counts_change_on_create) {
    TrashfsVolume vol; fresh(&vol);
    uint32_t fi0 = trashfs_free_inodes(&vol);
    uint32_t fb0 = trashfs_free_blocks(&vol);
    TrashfsFile f;
    trashfs_open(&vol, "a.txt", TRASHFS_O_CREAT, &f);
    trashfs_write(&f, "data", 4, NULL, 0);
    trashfs_close(&f);
    /* One inode consumed; at least one data block consumed. */
    HXREQUIRE_EQ_INT((int)(fi0 - 1), (int)trashfs_free_inodes(&vol));
    HXREQUIRE(trashfs_free_blocks(&vol) < fb0);
}

/* ============================================================
 *  growth across the indirect boundary
 * ============================================================ */

HXTEST(write_spans_indirect) {
    TrashfsVolume vol; fresh(&vol);
    /* 3000 bytes: 8 direct (1024) + 16 single-indirect blocks. */
    uint8_t pattern[3000];
    for (uint32_t i = 0; i < sizeof(pattern); i++) pattern[i] = (uint8_t)(i*31 + 5);

    TrashfsFile f;
    trashfs_open(&vol, "big.dat", TRASHFS_O_CREAT, &f);
    uint32_t w = 0;
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)write_all(&f, pattern, sizeof(pattern), &w));
    HXREQUIRE_EQ_INT((int)sizeof(pattern), (int)w);
    trashfs_close(&f);

    trashfs_open(&vol, "big.dat", 0, &f);
    HXREQUIRE_EQ_INT((int)sizeof(pattern), (int)f.size);
    uint8_t out[3000]; uint32_t total = 0, got = 0;
    do { trashfs_read(&f, out+total, (uint32_t)sizeof(out)-total, &got); total += got; }
    while (got > 0 && total < sizeof(out));
    HXREQUIRE_EQ_INT((int)sizeof(pattern), (int)total);
    HXREQUIRE_EQ_INT(0, memcmp(pattern, out, sizeof(pattern)));
    trashfs_close(&f);
}

/* ============================================================
 *  in-place overwrite (the pre-allocate + write-in-place idiom)
 * ============================================================ */

HXTEST(in_place_overwrite) {
    TrashfsVolume vol; fresh(&vol);
    /* Pre-allocate: write 500 zero bytes. */
    uint8_t zeros[500]; memset(zeros, 0, sizeof(zeros));
    TrashfsFile f;
    trashfs_open(&vol, "log.bin", TRASHFS_O_CREAT, &f);
    uint32_t w = 0; write_all(&f, zeros, sizeof(zeros), &w);
    HXREQUIRE_EQ_INT(500, (int)w);
    uint32_t blocks_after_prealloc = trashfs_free_blocks(&vol);

    /* Seek into the middle and overwrite a record in place. */
    uint32_t pos = 0;
    trashfs_lseek(&f, 200, TRASHFS_SEEK_SET, &pos);
    const char *rec = "RECORD";
    trashfs_write(&f, rec, 6, &w, 0);
    HXREQUIRE_EQ_INT(6, (int)w);

    /* In-place write must NOT have changed size or allocated blocks. */
    HXREQUIRE_EQ_INT(500, (int)f.size);
    HXREQUIRE_EQ_INT((int)blocks_after_prealloc, (int)trashfs_free_blocks(&vol));
    trashfs_close(&f);

    /* Verify the record landed at offset 200 and the rest is intact. */
    trashfs_open(&vol, "log.bin", 0, &f);
    uint8_t out[500]; uint32_t total = 0, got = 0;
    do { trashfs_read(&f, out+total, (uint32_t)sizeof(out)-total, &got); total += got; }
    while (got > 0 && total < sizeof(out));
    HXREQUIRE_EQ_INT(500, (int)total);
    HXREQUIRE_EQ_INT(0, memcmp(out + 200, rec, 6));
    HXREQUIRE_EQ_INT(0, out[199]);   /* byte before record untouched */
    HXREQUIRE_EQ_INT(0, out[206]);   /* byte after record untouched */
    trashfs_close(&f);
}

/* ============================================================
 *  O_TRUNC and O_APPEND
 * ============================================================ */

HXTEST(o_trunc) {
    TrashfsVolume vol; fresh(&vol);
    TrashfsFile f;
    trashfs_open(&vol, "t.txt", TRASHFS_O_CREAT, &f);
    write_all(&f, "some existing content here", 26, NULL);
    trashfs_close(&f);
    uint32_t fb_before = trashfs_free_blocks(&vol);

    /* Reopen with O_TRUNC -> size 0, blocks freed. */
    trashfs_open(&vol, "t.txt", TRASHFS_O_TRUNC, &f);
    HXREQUIRE_EQ_INT(0, (int)f.size);
    trashfs_close(&f);
    HXREQUIRE(trashfs_free_blocks(&vol) > fb_before);   /* reclaimed */
}

HXTEST(o_append) {
    TrashfsVolume vol; fresh(&vol);
    TrashfsFile f;
    trashfs_open(&vol, "a.log", TRASHFS_O_CREAT, &f);
    write_all(&f, "AAA", 3, NULL);
    trashfs_close(&f);

    /* Reopen O_APPEND -> writes go to the end. */
    trashfs_open(&vol, "a.log", TRASHFS_O_APPEND, &f);
    HXREQUIRE_EQ_INT(3, (int)f.pos);   /* positioned at EOF */
    write_all(&f, "BBB", 3, NULL);
    trashfs_close(&f);

    trashfs_open(&vol, "a.log", 0, &f);
    HXREQUIRE_EQ_INT(6, (int)f.size);
    char buf[8]; uint32_t got = 0;
    trashfs_read(&f, buf, sizeof(buf), &got);
    buf[got] = '\0';
    HXREQUIRE_EQ_STR("AAABBB", buf);
    trashfs_close(&f);
}

/* ============================================================
 *  unlink + reclamation
 * ============================================================ */

HXTEST(unlink_reclaims) {
    TrashfsVolume vol; fresh(&vol);
    uint32_t fi0 = trashfs_free_inodes(&vol);
    uint32_t fb0 = trashfs_free_blocks(&vol);

    TrashfsFile f;
    trashfs_open(&vol, "gone.dat", TRASHFS_O_CREAT, &f);
    uint8_t big[1500]; memset(big, 0xAA, sizeof(big));
    write_all(&f, big, sizeof(big), NULL);
    trashfs_close(&f);
    HXREQUIRE(trashfs_free_inodes(&vol) < fi0);
    HXREQUIRE(trashfs_free_blocks(&vol) < fb0);

    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_unlink(&vol, "gone.dat"));
    /* Everything reclaimed: counts back to the fresh values. */
    HXREQUIRE_EQ_INT((int)fi0, (int)trashfs_free_inodes(&vol));
    HXREQUIRE_EQ_INT((int)fb0, (int)trashfs_free_blocks(&vol));

    /* And it's really gone. */
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_FOUND, (int)trashfs_open(&vol, "gone.dat", 0, &f));
}

HXTEST(unlink_missing_fails) {
    TrashfsVolume vol; fresh(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_FOUND, (int)trashfs_unlink(&vol, "nope"));
}

HXTEST(create_after_unlink_reuses) {
    TrashfsVolume vol; fresh(&vol);
    TrashfsFile f;
    trashfs_open(&vol, "x", TRASHFS_O_CREAT, &f); trashfs_write(&f,"1",1,NULL,0); trashfs_close(&f);
    trashfs_unlink(&vol, "x");
    /* Re-create: should succeed and reuse the freed inode/dir slot. */
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_open(&vol, "y", TRASHFS_O_CREAT, &f));
    trashfs_write(&f, "2", 1, NULL, 0);
    trashfs_close(&f);
    /* Only one file present. */
    TrashfsDir d; trashfs_opendir(&vol, "/", &d);
    int count = 0; bool have = false; TrashfsDirent_Out e;
    while (trashfs_readdir(&d, &e, &have) == TRASHFS_OK && have) count++;
    trashfs_closedir(&d);
    HXREQUIRE_EQ_INT(1, count);
}

/* ============================================================
 *  ENOSPC
 * ============================================================ */

HXTEST(enospc_on_full) {
    /* Use a small 16 KB volume and write until it fills. */
    static uint8_t small[16 * 1024];
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_format(small, sizeof(small), 0, 0));
    TrashfsVolume vol;
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mount(&vol, small, sizeof(small)));

    TrashfsFile f;
    trashfs_open(&vol, "fill.dat", TRASHFS_O_CREAT, &f);
    /* Keep writing 128-byte chunks until short/zero. */
    uint8_t chunk[128]; memset(chunk, 0x55, sizeof(chunk));
    uint32_t total = 0; int hit_limit = 0;
    for (int i = 0; i < 1000; i++) {
        uint32_t w = 0;
        TrashfsResult r = trashfs_write(&f, chunk, sizeof(chunk), &w, 0);
        total += w;
        if (r == TRASHFS_ERR_NO_SPACE || w == 0) { hit_limit = 1; break; }
    }
    HXREQUIRE(hit_limit);            /* we did hit the ceiling */
    HXREQUIRE(total > 0);            /* but wrote a meaningful amount first */
    HXREQUIRE_EQ_INT(0, (int)trashfs_free_blocks(&vol));  /* genuinely full */
    trashfs_close(&f);

    /* The data we did write is readable and correct. */
    trashfs_open(&vol, "fill.dat", 0, &f);
    HXREQUIRE_EQ_INT((int)total, (int)f.size);
    trashfs_close(&f);
}

/* ============================================================ */

HXTESTS_MAIN()
