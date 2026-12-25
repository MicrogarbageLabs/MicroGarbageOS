/* Tests for hxFAT: every scenario runs once per format the build
 * has (FAT12, FAT16, FAT32, and exFAT with HXFAT_EXFAT=1), on a RAM
 * disk formatted by hxfat_mkfs. Cross-checks against the Linux tools
 * are in test_hxfat_compat.c.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
/* The exFAT build (HXFAT_EXFAT, the *-exfat targets) runs these too,
 * so its suite needs its own name: hxci wants every test id unique. */
#if HXFAT_EXFAT
#define HXTESTS_SUITE "hxfat_exfat"
#else
#define HXTESTS_SUITE "hxfat"
#endif
#include "hxtests.h"
#include "storage/hxfat.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================
 *  A RAM disk with any sector size, which can lose power
 * ============================================================ */

typedef struct {
    uint8_t *mem;
    uint32_t ss;
    uint64_t n;
    long     writes;
    long     cut_after;   /* -1: never; else writes past this many are dropped */
} Ram;

static int ram_read(void *ctx, uint64_t lba, void *buf, uint32_t count) {
    Ram *r = (Ram *)ctx;
    if (lba + count > r->n) return -5;
    memcpy(buf, r->mem + lba * r->ss, (size_t)count * r->ss);
    return 0;
}

static int ram_write(void *ctx, uint64_t lba, const void *buf, uint32_t count) {
    Ram *r = (Ram *)ctx;
    if (lba + count > r->n) return -5;
    if (r->cut_after >= 0 && r->writes >= r->cut_after) return 0;   /* the power is off */
    r->writes++;
    memcpy(r->mem + lba * r->ss, buf, (size_t)count * r->ss);
    return 0;
}

static void ram_open(Ram *r, BlockDev *bd, uint64_t bytes, uint32_t ss) {
    r->ss = ss;
    r->n = bytes / ss;
    r->mem = (uint8_t *)calloc(1, (size_t)bytes);
    r->writes = 0;
    r->cut_after = -1;
    HXREQUIRE(r->mem != NULL);
    memset(bd, 0, sizeof *bd);
    bd->ctx = r;
    bd->read = ram_read;
    bd->write = ram_write;
    bd->sector_size = ss;
    bd->sector_count = r->n;
}

static void ram_close(Ram *r) {
    free(r->mem);
    r->mem = NULL;
}

/* ============================================================
 *  Per-format setup
 * ============================================================ */

static const uint8_t k_types[] = {
#if HXFAT_FAT12
    HXFAT_TYPE_FAT12,
#endif
#if HXFAT_FAT16
    HXFAT_TYPE_FAT16,
#endif
#if HXFAT_FAT32
    HXFAT_TYPE_FAT32,
#endif
#if HXFAT_EXFAT
    HXFAT_TYPE_EXFAT,
#endif
};
#define NTYPES (sizeof k_types / sizeof k_types[0])

static uint64_t vol_bytes(uint8_t type) {
    switch (type) {
    case HXFAT_TYPE_FAT12: return 2u << 20;
    case HXFAT_TYPE_FAT16: return 24u << 20;
    case HXFAT_TYPE_FAT32: return 40u << 20;
    default:               return 12u << 20;
    }
}

static uint8_t g_work[16384];
static HxFat g_fs;      /* big: keep it off the stack */

#define OK(e) HXREQUIRE_EQ_INT(0, (int)(e))

static void fresh(Ram *r, BlockDev *bd, uint8_t type, uint32_t ss, uint32_t cbytes) {
    ram_open(r, bd, vol_bytes(type), ss);
    HxFatMkfsOpts o = { type, cbytes, "HXTEST", 0x1234, 0 };
    OK(hxfat_mkfs(bd, &o, g_work, sizeof g_work));
    OK(hxfat_mount(&g_fs, bd, 0));
    HXREQUIRE_EQ_INT(type, hxfat_type(&g_fs));
}

static void remount(BlockDev *bd) {
    OK(hxfat_unmount(&g_fs));
    OK(hxfat_mount(&g_fs, bd, 0));
}

static void put_file(const char *path, const void *data, size_t n) {
    HxFatFile f;
    OK(hxfat_open(&g_fs, &f, path, HXFAT_O_WRONLY | HXFAT_O_CREAT | HXFAT_O_TRUNC));
    HXREQUIRE_EQ_INT((int)n, hxfat_write(&f, data, n));
    OK(hxfat_close(&f));
}

static void check_file(const char *path, const void *data, size_t n) {
    HxFatFile f;
    int rc = hxfat_open(&g_fs, &f, path, HXFAT_O_RDONLY);
    if (rc) hxtests_note("open %s: %d", path, rc);
    OK(rc);
    HXREQUIRE_EQ_UINT(n, hxfat_size(&f));
    uint8_t *buf = (uint8_t *)malloc(n + 16);
    HXREQUIRE(buf != NULL);
    HXREQUIRE_EQ_INT((int)n, hxfat_read(&f, buf, n + 16));
    HXCHECK_EQ_MEM(data, buf, n);
    HXCHECK_EQ_INT(0, hxfat_read(&f, buf, 1));
    free(buf);
    OK(hxfat_close(&f));
}

static int count_dir(const char *path) {
    HxFatDir d;
    HxFatStat st;
    OK(hxfat_opendir(&g_fs, &d, path));
    int n = 0, rc;
    while ((rc = hxfat_readdir(&d, &st)) == 1) n++;
    HXREQUIRE_EQ_INT(0, rc);
    return n;
}

static uint32_t free_clusters(void) {
    HxFatStatfs s;
    OK(hxfat_statfs(&g_fs, &s));
    return s.free_clusters;
}

static void pattern(uint8_t *p, size_t n, uint32_t seed) {
    for (size_t i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        p[i] = (uint8_t)(seed >> 16);
    }
}

/* ============================================================
 *  Scenarios
 * ============================================================ */

HXTEST(mkfs_mount_empty) {
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        HXCHECK_EQ_INT(0, count_dir("/"));
        HxFatStatfs s;
        OK(hxfat_statfs(&g_fs, &s));
        HXCHECK(s.free_clusters > 0 && s.free_clusters <= s.clusters);
        HXCHECK_EQ_INT(0, g_fs.was_dirty);
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

HXTEST(small_file_round_trip) {
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        static const char msg[] = "hello, garbage world\n";
        put_file("hello.txt", msg, sizeof msg - 1);
        check_file("/hello.txt", msg, sizeof msg - 1);
        remount(&bd);
        check_file("HELLO.TXT", msg, sizeof msg - 1);     /* case-insensitive */
        HxFatStat st;
        OK(hxfat_stat(&g_fs, "Hello.Txt", &st));
        HXCHECK_EQ_STR("hello.txt", st.name);            /* the stored case */
        HXCHECK_EQ_UINT(sizeof msg - 1, st.size);
        HXCHECK(st.mtime >= 1735689600 && st.mtime < 1735689600 + 86400);
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

HXTEST(long_and_unicode_names) {
    static const char *names[] = {
        "A much longer file name than eight dot three.data",
        "MixedCase.Txt",
        "lower.txt",
        "UPPER.TXT",
        "caf\xc3\xa9 cr\xc3\xa8me.txt",                       /* café crème */
        "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e.md",            /* 日本語 */
        "emoji \xf0\x9f\x97\x91.bin",                         /* a wastebasket, a surrogate pair */
        "two.dots.in.name",
        ".hidden",
        "spaces in name",
        "trailing",
        "x",
        /* 255 characters: the longest a name may be */
        "0123456789012345678901234567890123456789012345678901234567890123456789"
        "0123456789012345678901234567890123456789012345678901234567890123456789"
        "0123456789012345678901234567890123456789012345678901234567890123456789"
        "012345678901234567890123456789012345678901234",
    };
    const int n = (int)(sizeof names / sizeof names[0]);
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        for (int i = 0; i < n; i++) put_file(names[i], names[i], strlen(names[i]));
        remount(&bd);
        for (int i = 0; i < n; i++) check_file(names[i], names[i], strlen(names[i]));
        HXCHECK_EQ_INT(n, count_dir(""));
        /* readdir gives back exactly the names written */
        HxFatDir d;
        HxFatStat st;
        OK(hxfat_opendir(&g_fs, &d, "/"));
        int seen = 0;
        while (hxfat_readdir(&d, &st) == 1)
            for (int i = 0; i < n; i++)
                if (strcmp(st.name, names[i]) == 0) seen++;
        HXCHECK_EQ_INT(n, seen);
        /* too long, and bad characters */
        HxFatFile f;
        char big[300];
        memset(big, 'a', 256);
        big[256] = 0;
        HXCHECK_EQ_INT(-HXFAT_ENAMETOOLONG, hxfat_open(&g_fs, &f, big, HXFAT_O_RDWR | HXFAT_O_CREAT));
        HXCHECK_EQ_INT(-HXFAT_EINVAL, hxfat_open(&g_fs, &f, "a?b", HXFAT_O_RDWR | HXFAT_O_CREAT));
        HXCHECK_EQ_INT(-HXFAT_EINVAL, hxfat_open(&g_fs, &f, "bad\xff", HXFAT_O_RDWR | HXFAT_O_CREAT));
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

#if HXFAT_ANY_FAT
HXTEST(fat_short_name_tails) {
    /* Names that share a basis get distinct ~N short names, and a
     * name can be found by its short name. */
    for (size_t t = 0; t < NTYPES; t++) {
        if (k_types[t] == HXFAT_TYPE_EXFAT) continue;
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        char name[64];
        for (int i = 0; i < 12; i++) {
            snprintf(name, sizeof name, "Long File Name %02d.text", i);
            put_file(name, name, strlen(name));
        }
        remount(&bd);
        for (int i = 0; i < 12; i++) {
            snprintf(name, sizeof name, "Long File Name %02d.text", i);
            check_file(name, name, strlen(name));
        }
        HxFatStat st;
        OK(hxfat_stat(&g_fs, "LONGFI~1.TEX", &st));
        HXCHECK_EQ_STR("Long File Name 00.text", st.name);
        OK(hxfat_stat(&g_fs, "longfi~2.tex", &st));
        HXCHECK_EQ_STR("Long File Name 01.text", st.name);
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}
#endif

HXTEST(big_file_odd_chunks) {
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        size_t n = k_types[t] == HXFAT_TYPE_FAT12 ? (1u << 20) : (5u << 20) + 1234;
        uint8_t *data = (uint8_t *)malloc(n), *back = (uint8_t *)malloc(n);
        HXREQUIRE(data && back);
        pattern(data, n, 7);
        HxFatFile f;
        OK(hxfat_open(&g_fs, &f, "big.bin", HXFAT_O_RDWR | HXFAT_O_CREAT));
        size_t off = 0, step = 1;
        while (off < n) {
            size_t k = step < n - off ? step : n - off;
            HXREQUIRE_EQ_INT((int)k, hxfat_write(&f, data + off, k));
            off += k;
            step = step * 3 + 17;
            if (step > 300000) step = 511;
        }
        /* random reads before closing */
        for (int i = 0; i < 200; i++) {
            size_t p = ((size_t)i * 7919u * 104729u) % n, k = (size_t)(i * 37) % 9000 + 1;
            if (p + k > n) k = n - p;
            HXREQUIRE_EQ_INT((int64_t)p, hxfat_seek(&f, (int64_t)p, HXFAT_SEEK_SET));
            HXREQUIRE_EQ_INT((int)k, hxfat_read(&f, back, k));
            HXREQUIRE_EQ_MEM(data + p, back, k);
        }
        OK(hxfat_close(&f));
        remount(&bd);
        check_file("big.bin", data, n);
        /* overwrite a stretch in the middle */
        OK(hxfat_open(&g_fs, &f, "big.bin", HXFAT_O_RDWR));
        pattern(data + 1000, 70000, 99);
        HXREQUIRE_EQ_INT(1000, hxfat_seek(&f, 1000, HXFAT_SEEK_SET));
        HXREQUIRE_EQ_INT(70000, hxfat_write(&f, data + 1000, 70000));
        OK(hxfat_close(&f));
        remount(&bd);
        check_file("big.bin", data, n);
        free(data);
        free(back);
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

HXTEST(directories) {
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        OK(hxfat_mkdir(&g_fs, "a"));
        OK(hxfat_mkdir(&g_fs, "a/b"));
        OK(hxfat_mkdir(&g_fs, "/a/b/Deep Directory Name"));
        HXCHECK_EQ_INT(-HXFAT_EEXIST, hxfat_mkdir(&g_fs, "A"));
        HXCHECK_EQ_INT(-HXFAT_ENOENT, hxfat_mkdir(&g_fs, "nope/x"));
        put_file("a/b/Deep Directory Name/f.txt", "deep", 4);
        put_file("a/top.txt", "top", 3);
        check_file("a/b/../b/./Deep Directory Name/f.txt", "deep", 4);
        check_file("/a/b/../../a/top.txt", "top", 3);
        HXCHECK_EQ_INT(-HXFAT_ENOTDIR, hxfat_mkdir(&g_fs, "a/top.txt/x"));
        HXCHECK_EQ_INT(-HXFAT_ENOTEMPTY, hxfat_unlink(&g_fs, "a/b"));
        HxFatFile f;
        HXCHECK_EQ_INT(-HXFAT_EISDIR, hxfat_open(&g_fs, &f, "a/b", HXFAT_O_RDONLY));
        HxFatStat st;
        OK(hxfat_stat(&g_fs, "a/b", &st));
        HXCHECK(st.attr & HXFAT_ATTR_DIR);
        remount(&bd);
        HXCHECK_EQ_INT(2, count_dir("a"));
        HXCHECK_EQ_INT(1, count_dir("a/b/deep directory name"));
        OK(hxfat_unlink(&g_fs, "a/b/Deep Directory Name/f.txt"));
        OK(hxfat_unlink(&g_fs, "a/b/Deep Directory Name"));
        OK(hxfat_unlink(&g_fs, "a/b"));
        HXCHECK_EQ_INT(1, count_dir("a"));
        HXCHECK_EQ_INT(-HXFAT_ENOENT, hxfat_stat(&g_fs, "a/b", &st));
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

HXTEST(directory_growth) {
    /* Hundreds of long names: subdirectories grow cluster by cluster,
     * and a FAT12/16 root fills up. */
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        OK(hxfat_mkdir(&g_fs, "many"));
        char name[96];
        const int n = 400;
        for (int i = 0; i < n; i++) {
            snprintf(name, sizeof name, "many/a file with a long name number %04d.dat", i);
            put_file(name, &i, sizeof i);
        }
        remount(&bd);
        HXCHECK_EQ_INT(n, count_dir("many"));
        for (int i = 0; i < n; i += 37) {
            snprintf(name, sizeof name, "many/A FILE WITH A LONG NAME NUMBER %04d.DAT", i);
            check_file(name, &i, sizeof i);
        }
        /* delete every other one, then refill the holes */
        for (int i = 0; i < n; i += 2) {
            snprintf(name, sizeof name, "many/a file with a long name number %04d.dat", i);
            OK(hxfat_unlink(&g_fs, name));
        }
        HXCHECK_EQ_INT(n / 2, count_dir("many"));
        for (int i = 0; i < n; i += 2) {
            snprintf(name, sizeof name, "many/again %d", i);
            put_file(name, &i, sizeof i);
        }
        HXCHECK_EQ_INT(n, count_dir("many"));
        if (k_types[t] == HXFAT_TYPE_FAT12 || k_types[t] == HXFAT_TYPE_FAT16) {
            int made = 0, rc = 0;
            for (made = 0; made < 2000; made++) {
                snprintf(name, sizeof name, "root file %d with a long name", made);
                HxFatFile f;
                rc = hxfat_open(&g_fs, &f, name, HXFAT_O_WRONLY | HXFAT_O_CREAT);
                if (rc) break;
                OK(hxfat_close(&f));
            }
            HXCHECK_EQ_INT(-HXFAT_ENOSPC, rc);
            HXCHECK(made > 50);
        }
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

HXTEST(rename_and_replace) {
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        OK(hxfat_mkdir(&g_fs, "src"));
        OK(hxfat_mkdir(&g_fs, "dst"));
        OK(hxfat_mkdir(&g_fs, "src/sub"));
        put_file("src/sub/inner.txt", "inner", 5);
        put_file("src/one.txt", "one", 3);
        put_file("dst/two.txt", "two", 3);
        OK(hxfat_rename(&g_fs, "src/one.txt", "dst/A New Long Name.txt"));
        check_file("dst/a new long name.txt", "one", 3);
        HxFatStat st;
        HXCHECK_EQ_INT(-HXFAT_ENOENT, hxfat_stat(&g_fs, "src/one.txt", &st));
        /* replace an existing file */
        OK(hxfat_rename(&g_fs, "dst/A New Long Name.txt", "dst/two.txt"));
        check_file("dst/two.txt", "one", 3);
        HXCHECK_EQ_INT(1, count_dir("dst"));
        /* change of case only */
        OK(hxfat_rename(&g_fs, "dst/two.txt", "dst/TWO.txt"));
        OK(hxfat_stat(&g_fs, "dst/two.txt", &st));
        HXCHECK_EQ_STR("TWO.txt", st.name);
        /* move a directory: its contents and ".." follow */
        OK(hxfat_rename(&g_fs, "src/sub", "dst/moved"));
        check_file("dst/moved/inner.txt", "inner", 5);
        check_file("dst/moved/../TWO.txt", "one", 3);
        HXCHECK_EQ_INT(-HXFAT_EINVAL, hxfat_rename(&g_fs, "dst", "dst/moved/dst"));
        HXCHECK_EQ_INT(-HXFAT_EINVAL, hxfat_rename(&g_fs, "dst", "dst/x"));
        HXCHECK_EQ_INT(-HXFAT_EISDIR, hxfat_rename(&g_fs, "dst/TWO.txt", "src"));
        HXCHECK_EQ_INT(-HXFAT_ENOTEMPTY, hxfat_rename(&g_fs, "src", "dst"));
        remount(&bd);
        check_file("dst/moved/inner.txt", "inner", 5);
        HXCHECK_EQ_INT(0, count_dir("src"));
        /* an open file can't be renamed or removed */
        HxFatFile f;
        OK(hxfat_open(&g_fs, &f, "dst/TWO.txt", HXFAT_O_RDONLY));
        HXCHECK_EQ_INT(-HXFAT_EBUSY, hxfat_unlink(&g_fs, "dst/TWO.txt"));
        HXCHECK_EQ_INT(-HXFAT_EBUSY, hxfat_rename(&g_fs, "dst/TWO.txt", "x"));
        OK(hxfat_close(&f));
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

HXTEST(seek_truncate_and_gaps) {
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        HxFatFile f;
        OK(hxfat_open(&g_fs, &f, "gap.bin", HXFAT_O_RDWR | HXFAT_O_CREAT));
        HXREQUIRE_EQ_INT(5, hxfat_write(&f, "start", 5));
        HXREQUIRE_EQ_INT(100000, hxfat_seek(&f, 100000, HXFAT_SEEK_SET));
        HXREQUIRE_EQ_INT(3, hxfat_write(&f, "end", 3));
        HXCHECK_EQ_UINT(100003, hxfat_size(&f));
        OK(hxfat_close(&f));
        remount(&bd);
        uint8_t *buf = (uint8_t *)calloc(1, 100003), *got = (uint8_t *)malloc(100003);
        HXREQUIRE(buf && got);
        memcpy(buf, "start", 5);
        memcpy(buf + 100000, "end", 3);
        check_file("gap.bin", buf, 100003);

        uint32_t before = free_clusters();
        OK(hxfat_open(&g_fs, &f, "gap.bin", HXFAT_O_RDWR));
        OK(hxfat_truncate(&f, 10));
        HXCHECK_EQ_UINT(10, hxfat_size(&f));
        HXCHECK(free_clusters() > before);
        /* grow by truncate: the new part reads as zeros */
        OK(hxfat_truncate(&f, 70000));
        HXREQUIRE_EQ_INT(0, hxfat_seek(&f, 0, HXFAT_SEEK_SET));
        HXREQUIRE_EQ_INT(70000, hxfat_read(&f, got, 100003));
        memset(buf + 10, 0, 100003 - 10);
        HXCHECK_EQ_MEM(buf, got, 70000);
        HXCHECK_EQ_INT(70000, hxfat_seek(&f, 0, HXFAT_SEEK_END));
        HXCHECK_EQ_INT(69990, hxfat_seek(&f, -10, HXFAT_SEEK_CUR));
        HXCHECK_EQ_INT(-HXFAT_EINVAL, hxfat_seek(&f, -1, HXFAT_SEEK_SET));
        OK(hxfat_close(&f));
        remount(&bd);
        check_file("gap.bin", buf, 70000);
        /* O_TRUNC and O_APPEND */
        OK(hxfat_open(&g_fs, &f, "gap.bin", HXFAT_O_WRONLY | HXFAT_O_TRUNC));
        HXCHECK_EQ_UINT(0, hxfat_size(&f));
        OK(hxfat_close(&f));
        OK(hxfat_open(&g_fs, &f, "gap.bin", HXFAT_O_WRONLY | HXFAT_O_APPEND));
        HXREQUIRE_EQ_INT(2, hxfat_write(&f, "ab", 2));
        HXREQUIRE_EQ_INT(0, hxfat_seek(&f, 0, HXFAT_SEEK_SET));
        HXREQUIRE_EQ_INT(2, hxfat_write(&f, "cd", 2));
        HXCHECK_EQ_INT(-HXFAT_EBADF, hxfat_read(&f, got, 1));
        OK(hxfat_close(&f));
        check_file("gap.bin", "abcd", 4);
        free(buf);
        free(got);
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

HXTEST(fill_the_disk_and_free_it) {
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        uint32_t empty = free_clusters();
        static uint8_t chunk[65536];
        pattern(chunk, sizeof chunk, 3);
        int files = 0, rc = 0;
        for (; files < 1000 && !rc; files++) {
            char name[32];
            snprintf(name, sizeof name, "fill%03d", files);
            HxFatFile f;
            rc = hxfat_open(&g_fs, &f, name, HXFAT_O_WRONLY | HXFAT_O_CREAT);
            if (rc) break;
            for (int k = 0; k < 64; k++) {
                int32_t w = hxfat_write(&f, chunk, sizeof chunk);
                if (w != (int32_t)sizeof chunk) {
                    if (w >= 0) w = hxfat_write(&f, chunk, sizeof chunk);
                    HXCHECK_EQ_INT(-HXFAT_ENOSPC, w);
                    rc = -HXFAT_ENOSPC;
                    break;
                }
            }
            OK(hxfat_close(&f));
        }
        HXCHECK_EQ_INT(-HXFAT_ENOSPC, rc);
        HXCHECK(free_clusters() == 0);
        remount(&bd);
        HXCHECK_EQ_UINT(0, free_clusters());
        for (int i = 0; i < files; i++) {
            char name[32];
            snprintf(name, sizeof name, "fill%03d", i);
            HxFatStat st;
            if (hxfat_stat(&g_fs, name, &st) == 0) OK(hxfat_unlink(&g_fs, name));
        }
        HXCHECK_EQ_UINT(empty, free_clusters());
        remount(&bd);
        HXCHECK_EQ_UINT(empty, free_clusters());
        HXCHECK_EQ_INT(0, count_dir("/"));
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

HXTEST(readonly_and_busy) {
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        put_file("f", "x", 1);
        OK(hxfat_chmod(&g_fs, "f", HXFAT_ATTR_RDONLY));
        HxFatFile f, g;
        HXCHECK_EQ_INT(-HXFAT_EACCES, hxfat_open(&g_fs, &f, "f", HXFAT_O_RDWR));
        HXCHECK_EQ_INT(-HXFAT_EACCES, hxfat_unlink(&g_fs, "f"));
        OK(hxfat_chmod(&g_fs, "f", 0));
        OK(hxfat_open(&g_fs, &f, "f", HXFAT_O_RDWR));
        HXCHECK_EQ_INT(-HXFAT_EBUSY, hxfat_open(&g_fs, &g, "f", HXFAT_O_RDONLY));
        OK(hxfat_close(&f));
        OK(hxfat_open(&g_fs, &f, "f", HXFAT_O_RDONLY));
        OK(hxfat_open(&g_fs, &g, "f", HXFAT_O_RDONLY));   /* readers share */
        OK(hxfat_close(&g));
        OK(hxfat_close(&f));
        HXCHECK_EQ_INT(-HXFAT_EEXIST, hxfat_open(&g_fs, &f, "f", HXFAT_O_RDWR | HXFAT_O_CREAT | HXFAT_O_EXCL));
        OK(hxfat_unmount(&g_fs));

        OK(hxfat_mount(&g_fs, &bd, HXFAT_MOUNT_RDONLY));
        check_file("f", "x", 1);
        HXCHECK_EQ_INT(-HXFAT_EROFS, hxfat_open(&g_fs, &f, "f", HXFAT_O_RDWR));
        HXCHECK_EQ_INT(-HXFAT_EROFS, hxfat_mkdir(&g_fs, "d"));
        HXCHECK_EQ_INT(-HXFAT_EROFS, hxfat_unlink(&g_fs, "f"));
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

HXTEST(dirty_flag) {
    for (size_t t = 0; t < NTYPES; t++) {
        if (k_types[t] == HXFAT_TYPE_FAT12) continue;   /* FAT12 has no dirty flag */
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        OK(hxfat_unmount(&g_fs));
        OK(hxfat_mount(&g_fs, &bd, 0));
        HXCHECK_EQ_INT(0, g_fs.was_dirty);
        put_file("f", "x", 1);
        /* "Power cut": drop the mount without unmounting. */
        OK(hxfat_mount(&g_fs, &bd, 0));
        HXCHECK_EQ_INT(1, g_fs.was_dirty);
        check_file("f", "x", 1);
        /* A volume found dirty stays dirty until something like fsck. */
        put_file("g", "y", 1);
        OK(hxfat_unmount(&g_fs));
        OK(hxfat_mount(&g_fs, &bd, 0));
        HXCHECK_EQ_INT(1, g_fs.was_dirty);
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

HXTEST(partitioned_and_big_sectors) {
    for (size_t t = 0; t < NTYPES; t++) {
        uint32_t sizes[] = { 512, 1024, 4096 };
        for (int s = 0; s < 3; s++) {
            if (sizes[s] > HXFAT_MAX_SECTOR_SIZE) continue;
            Ram r; BlockDev bd;
            ram_open(&r, &bd, vol_bytes(k_types[t]) + (1u << 20), sizes[s]);
            HxFatMkfsOpts o = { k_types[t], 0, NULL, 0, 1 };
            int rc = hxfat_mkfs(&bd, &o, g_work, sizeof g_work);
            if (rc == -HXFAT_EINVAL && k_types[t] == HXFAT_TYPE_FAT32 && sizes[s] > 512) {
                ram_close(&r);   /* 40 MB can't hold FAT32's 65525 clusters at this sector size */
                continue;
            }
            OK(rc);
            HXREQUIRE_EQ_INT(0x55, r.mem[510]);           /* an MBR */
            HXREQUIRE(r.mem[0x1C6] | r.mem[0x1C7] | r.mem[0x1C8]);   /* its start LBA */
            OK(hxfat_mount(&g_fs, &bd, 0));
            HXCHECK_EQ_INT(k_types[t], hxfat_type(&g_fs));
            HXCHECK(g_fs.part_lba != 0);
            uint8_t data[20000];
            pattern(data, sizeof data, (uint32_t)s);
            OK(hxfat_mkdir(&g_fs, "dir"));
            put_file("dir/data", data, sizeof data);
            remount(&bd);
            check_file("dir/data", data, sizeof data);
            OK(hxfat_unmount(&g_fs));
            ram_close(&r);
        }
    }
}

HXTEST(mount_rejects) {
    Ram r; BlockDev bd;
    ram_open(&r, &bd, 1u << 20, 512);
    HXCHECK_EQ_INT(-HXFAT_ENODEV, hxfat_mount(&g_fs, &bd, 0));   /* all zeros */
    /* An exFAT boot sector: ENOTSUP unless the build has exFAT. */
    memcpy(r.mem + 3, "EXFAT   ", 8);
    r.mem[510] = 0x55;
    r.mem[511] = 0xAA;
    int rc = hxfat_mount(&g_fs, &bd, 0);
#if HXFAT_EXFAT
    HXCHECK(rc < 0 && rc != -HXFAT_ENOTSUP);    /* recognised, but garbage */
#else
    HXCHECK_EQ_INT(-HXFAT_ENOTSUP, rc);
#endif
    HXCHECK_EQ_INT(-HXFAT_EINVAL, hxfat_mount(&g_fs, NULL, 0));
    ram_close(&r);
#if !HXFAT_EXFAT
    HxFatMkfsOpts o = { HXFAT_TYPE_EXFAT, 0, NULL, 0, 0 };
    ram_open(&r, &bd, 4u << 20, 512);
    HXCHECK_EQ_INT(-HXFAT_ENOTSUP, hxfat_mkfs(&bd, &o, g_work, sizeof g_work));
    ram_close(&r);
#endif
}

/* ============================================================
 *  Random operations against a model
 * ============================================================ */

#define MODEL_FILES 24
#define MODEL_MAX   (48 * 1024)

typedef struct {
    int      exists;
    uint32_t size;
    uint8_t  data[MODEL_MAX];
} ModelFile;

static ModelFile g_model[MODEL_FILES];

static void model_name(int i, char *out, size_t n) {
    static const char *dirs[] = { "", "d1/", "d1/d2/", "Another Directory/" };
    snprintf(out, n, "%sfile number %d%s", dirs[i % 4], i, i % 3 ? ".bin" : "");
}

static void model_verify(void) {
    for (int i = 0; i < MODEL_FILES; i++) {
        char name[96];
        model_name(i, name, sizeof name);
        HxFatStat st;
        int rc = hxfat_stat(&g_fs, name, &st);
        if (!g_model[i].exists) {
            HXREQUIRE_EQ_INT(-HXFAT_ENOENT, rc);
            continue;
        }
        HXREQUIRE_EQ_INT(0, rc);
        check_file(name, g_model[i].data, g_model[i].size);
    }
}

HXTEST(random_ops_against_model) {
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512,
              k_types[t] == HXFAT_TYPE_FAT16 || k_types[t] == HXFAT_TYPE_EXFAT ? 1024 : 0);
        memset(g_model, 0, sizeof g_model);
        OK(hxfat_mkdir(&g_fs, "d1"));
        OK(hxfat_mkdir(&g_fs, "d1/d2"));
        OK(hxfat_mkdir(&g_fs, "Another Directory"));
        uint32_t seed = 12345u + (uint32_t)t;
        static uint8_t buf[MODEL_MAX];
        for (int step = 0; step < 1500; step++) {
            seed = seed * 1664525u + 1013904223u;
            int i = (int)((seed >> 8) % MODEL_FILES), op = (int)((seed >> 20) % 10);
            char name[96];
            model_name(i, name, sizeof name);
            ModelFile *m = &g_model[i];
            if (op <= 4) {                                   /* write somewhere */
                uint32_t at = m->exists && m->size ? (seed >> 3) % (m->size + 1) : 0;
                uint32_t len = (seed >> 11) % 6000;
                if (at + len > MODEL_MAX) len = MODEL_MAX - at;
                pattern(buf, len, seed);
                HxFatFile f;
                OK(hxfat_open(&g_fs, &f, name, HXFAT_O_RDWR | HXFAT_O_CREAT));
                HXREQUIRE_EQ_INT(at, hxfat_seek(&f, at, HXFAT_SEEK_SET));
                HXREQUIRE_EQ_INT((int)len, hxfat_write(&f, buf, len));
                OK(hxfat_close(&f));
                if (!m->exists) { m->exists = 1; m->size = 0; }
                memcpy(m->data + at, buf, len);
                if (at + len > m->size) m->size = at + len;
            } else if (op == 5 && m->exists) {               /* truncate */
                uint32_t to = (seed >> 5) % MODEL_MAX;
                HxFatFile f;
                OK(hxfat_open(&g_fs, &f, name, HXFAT_O_RDWR));
                OK(hxfat_truncate(&f, to));
                OK(hxfat_close(&f));
                if (to > m->size) memset(m->data + m->size, 0, to - m->size);
                m->size = to;
            } else if (op == 6 && m->exists) {               /* delete */
                OK(hxfat_unlink(&g_fs, name));
                m->exists = 0;
            } else if (op == 7 && m->exists) {               /* rename onto another */
                int j = (int)((seed >> 4) % MODEL_FILES);
                if (j == i) continue;
                char to[96];
                model_name(j, to, sizeof to);
                OK(hxfat_rename(&g_fs, name, to));
                memcpy(&g_model[j], m, sizeof *m);
                m->exists = 0;
            } else if (op == 8) {
                remount(&bd);
            } else if (op == 9 && step % 50 == 9) {
                model_verify();
            }
        }
        model_verify();
        remount(&bd);
        model_verify();
        /* free space adds up: delete everything, compare with empty */
        for (int i = 0; i < MODEL_FILES; i++)
            if (g_model[i].exists) {
                char name[96];
                model_name(i, name, sizeof name);
                OK(hxfat_unlink(&g_fs, name));
            }
        OK(hxfat_unlink(&g_fs, "d1/d2"));
        OK(hxfat_unlink(&g_fs, "d1"));
        OK(hxfat_unlink(&g_fs, "Another Directory"));
        uint32_t after = free_clusters();
        HxFatStatfs s;
        OK(hxfat_statfs(&g_fs, &s));
        remount(&bd);
        g_fs.free_count = 0xFFFFFFFFu;   /* count it from the FAT/bitmap */
        HXCHECK_EQ_UINT(after, free_clusters());
        OK(hxfat_unmount(&g_fs));
        ram_close(&r);
    }
}

/* ============================================================
 *  Power loss: cut after every N writes of a workload
 * ============================================================ */

static int workload(void) {
    static uint8_t data[40000];
    pattern(data, sizeof data, 5);
    int rc = hxfat_mkdir(&g_fs, "w");
    if (rc) return rc;
    for (int i = 0; i < 6; i++) {
        char name[64];
        snprintf(name, sizeof name, "w/file with long name %d", i);
        HxFatFile f;
        rc = hxfat_open(&g_fs, &f, name, HXFAT_O_RDWR | HXFAT_O_CREAT);
        if (rc) return rc;
        int32_t w = hxfat_write(&f, data, sizeof data - (size_t)i * 5000);
        rc = hxfat_close(&f);
        if (w < 0) return (int)w;
        if (rc) return rc;
    }
    if ((rc = hxfat_unlink(&g_fs, "w/file with long name 1"))) return rc;
    if ((rc = hxfat_rename(&g_fs, "w/file with long name 2", "moved"))) return rc;
    HxFatFile f;
    if ((rc = hxfat_open(&g_fs, &f, "w/file with long name 3", HXFAT_O_RDWR))) return rc;
    if ((rc = hxfat_truncate(&f, 1234))) return rc;
    if ((rc = hxfat_close(&f))) return rc;
    return hxfat_unmount(&g_fs);
}

/* After a cut the volume mounts, every file reads to its end, and no
 * cluster belongs to two files. */
static void walk_check(const char *dir, uint8_t *owner, int *nfiles) {
    HxFatDir d;
    HxFatStat st;
    OK(hxfat_opendir(&g_fs, &d, dir));
    char path[HXFAT_PATH_MAX + HXFAT_NAME_MAX + 2];
    while (hxfat_readdir(&d, &st) == 1) {
        snprintf(path, sizeof path, "%s/%s", dir, st.name);
        HxFat *fs = &g_fs;
        HxFatNode node;
        if (st.attr & HXFAT_ATTR_DIR) {
            HxFatDir saved = d;
            walk_check(path, owner, nfiles);
            d = saved;
            continue;
        }
        HxFatFile f;
        OK(hxfat_open(fs, &f, path, HXFAT_O_RDONLY));
        node = f.node;
        static uint8_t buf[65536];
        int32_t got;
        uint64_t total = 0;
        while ((got = hxfat_read(&f, buf, sizeof buf)) > 0) total += (uint64_t)got;
        HXREQUIRE_EQ_INT(0, got);
        HXCHECK_EQ_UINT(st.size, total);
        /* mark its clusters through the file's own walk */
        (*nfiles)++;
        uint32_t n = (uint32_t)((node.data.size + fs->cbytes - 1) / fs->cbytes);
        for (uint32_t k = 0; k < n; k++) {
            HXREQUIRE_EQ_INT((int64_t)k * fs->cbytes, hxfat_seek(&f, (int64_t)k * fs->cbytes, HXFAT_SEEK_SET));
            HXREQUIRE(hxfat_read(&f, buf, 1) == 1 || f.node.valid <= (uint64_t)k * fs->cbytes);
            if (f.node.valid <= (uint64_t)k * fs->cbytes) break;
            uint32_t c = f.cur_clus;
            HXREQUIRE(c >= 2 && c <= fs->clusters + 1);
            HXCHECK_EQ_INT(0, owner[c]);
            owner[c] = 1;
        }
        OK(hxfat_close(&f));
    }
}

HXTEST(power_cut_every_write) {
    for (size_t t = 0; t < NTYPES; t++) {
        Ram r; BlockDev bd;
        fresh(&r, &bd, k_types[t], 512, 0);
        OK(hxfat_unmount(&g_fs));
        uint8_t *clean = (uint8_t *)malloc((size_t)(r.n * r.ss));
        HXREQUIRE(clean != NULL);
        memcpy(clean, r.mem, (size_t)(r.n * r.ss));
        OK(hxfat_mount(&g_fs, &bd, 0));
        r.writes = 0;
        OK(workload());
        long total = r.writes;
        HXREQUIRE(total > 10);
        int stride = total > 300 ? (int)(total / 300) : 1;
        for (long cut = 0; cut <= total; cut += stride) {
            memcpy(r.mem, clean, (size_t)(r.n * r.ss));
            r.writes = 0;
            r.cut_after = -1;
            OK(hxfat_mount(&g_fs, &bd, 0));
            r.cut_after = cut;
            (void)workload();            /* fails or not: the power went */
            r.cut_after = -1;
            int rc = hxfat_mount(&g_fs, &bd, 0);
            if (rc) hxtests_note("cut after %ld writes: mount %d", cut, rc);
            HXREQUIRE_EQ_INT(0, rc);
            uint8_t *owner = (uint8_t *)calloc(1, g_fs.clusters + 2);
            int nfiles = 0;
            walk_check("", owner, &nfiles);
            free(owner);
            OK(hxfat_unmount(&g_fs));
        }
        free(clean);
        ram_close(&r);
    }
}

HXTESTS_MAIN()
