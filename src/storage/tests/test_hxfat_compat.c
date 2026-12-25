/* hxFAT against the Linux tools: images hxFAT formats and writes must
 * pass fsck.fat / fsck.exfat and read back through mtools; images
 * mkfs.fat and mtools make must read back through hxFAT. Each test
 * skips itself when a tool it needs isn't installed (dosfstools,
 * mtools, exfatprogs), and on Windows.
 * Public domain (CC0). No warranty. */

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L   /* popen */
#endif

#define HXTESTS_IMPLEMENTATION
/* The exFAT build (HXFAT_EXFAT, the *-exfat targets) runs these too,
 * so its suite needs its own name: hxci wants every test id unique. */
#if HXFAT_EXFAT
#define HXTESTS_SUITE "hxfat_compat_exfat"
#else
#define HXTESTS_SUITE "hxfat_compat"
#endif
#include "hxtests.h"
#include "storage/hxfat.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

static HxFat g_fs;
static uint8_t g_work[65536];

#define OK(e) HXREQUIRE_EQ_INT(0, (int)(e))

/* ============================================================
 *  Tools
 * ============================================================ */

static const char *tool(const char *name) {
#ifdef _WIN32
    (void)name;
    return NULL;
#else
    static char found[8][256];
    static int next;
    static const char *dirs[] = { "/usr/sbin", "/sbin", "/usr/bin", "/bin", "/usr/local/sbin", "/usr/local/bin" };
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        char *p = found[next & 7];
        snprintf(p, sizeof found[0], "%s/%s", dirs[i], name);
        if (access(p, X_OK) == 0) { next++; return p; }
    }
    return NULL;
#endif
}

static const char *need(const char *name) {
    const char *t = tool(name);
    if (!t) hxtests_skip("%s is not installed", name);
    return t;
}

/* Run a shell command; its exit status, its output in out. */
static int run(const char *cmd, char *out, size_t outsz) {
#ifdef _WIN32
    (void)cmd; (void)out; (void)outsz;
    return -1;
#else
    char full[4200];
    snprintf(full, sizeof full, "MTOOLS_SKIP_CHECK=1 %s 2>&1", cmd);
    FILE *p = popen(full, "r");
    if (!p) return -1;
    size_t n = 0;
    if (out && outsz) {
        n = fread(out, 1, outsz - 1, p);
        out[n] = 0;
    } else {
        char sink[512];
        while (fread(sink, 1, sizeof sink, p) > 0) {}
    }
    int st = pclose(p);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#endif
}

static void img_path(char *out, size_t n, const char *name) {
    snprintf(out, n, "%s/%s", hxtests_dir(), name);
}

static void pattern(uint8_t *p, size_t n, uint32_t seed) {
    for (size_t i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        p[i] = (uint8_t)(seed >> 16);
    }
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
    uint8_t *buf = (uint8_t *)malloc(n + 1);
    HXREQUIRE(buf != NULL);
    HXREQUIRE_EQ_INT((int)n, hxfat_read(&f, buf, n + 1));
    HXCHECK_EQ_MEM(data, buf, n);
    free(buf);
    OK(hxfat_close(&f));
}

/* What every "hxFAT writes, the tools check" test does: directories,
 * long and non-ASCII names, a multi-cluster file, deletes, renames,
 * truncation, a directory big enough to grow. */
static uint8_t g_big[3 * 1024 * 1024 + 777];

static void workload(void) {
    pattern(g_big, sizeof g_big, 11);
    OK(hxfat_mkdir(&g_fs, "docs"));
    OK(hxfat_mkdir(&g_fs, "docs/Nested Directory With Long Name"));
    put_file("docs/readme.txt", "read me\n", 8);
    put_file("docs/Nested Directory With Long Name/caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac.txt", "unicode\n", 8);
    put_file("big.bin", g_big, sizeof g_big);
    put_file("MixedCase.Txt", "mixed\n", 6);
    put_file("delete me.tmp", "gone", 4);
    OK(hxfat_unlink(&g_fs, "delete me.tmp"));
    put_file("old name.txt", "renamed\n", 8);
    OK(hxfat_rename(&g_fs, "old name.txt", "docs/new name.txt"));
    put_file("shrink.bin", g_big, 100000);
    HxFatFile f;
    OK(hxfat_open(&g_fs, &f, "shrink.bin", HXFAT_O_RDWR));
    OK(hxfat_truncate(&f, 4097));
    OK(hxfat_close(&f));
    OK(hxfat_mkdir(&g_fs, "many"));
    char name[80];
    for (int i = 0; i < 150; i++) {
        snprintf(name, sizeof name, "many/entry number %03d with a long name.dat", i);
        put_file(name, name, strlen(name));
    }
    for (int i = 0; i < 150; i += 3) {
        snprintf(name, sizeof name, "many/entry number %03d with a long name.dat", i);
        OK(hxfat_unlink(&g_fs, name));
    }
}

/* ============================================================
 *  FAT: hxFAT writes, fsck.fat and mtools read
 * ============================================================ */

#if HXFAT_ANY_FAT

static void fat_ours_then_tools(uint8_t type, uint64_t bytes, int partition, uint32_t ss) {
    const char *fsck = need("fsck.fat");
    const char *mtype = need("mtype");
    char img[1024], cmd[4096], out[16384];
    snprintf(img, sizeof img, "%s/ours-fat%d%s-%u.img", hxtests_dir(), type, partition ? "-mbr" : "", (unsigned)ss);
    BlockDev bd;
    BlockDevFile bf;
    OK(blockdev_file_open(&bd, &bf, img, ss, bytes));
    HxFatMkfsOpts o = { type, 0, "HXFAT", 0xCAFE, (uint8_t)partition };
    OK(hxfat_mkfs(&bd, &o, g_work, sizeof g_work));
    OK(hxfat_mount(&g_fs, &bd, 0));
    HXREQUIRE_EQ_INT(type, hxfat_type(&g_fs));
    workload();
    OK(hxfat_unmount(&g_fs));
    blockdev_file_close(&bf);

    const char *at = partition ? "@@1M" : "";
    if (!partition) {
        snprintf(cmd, sizeof cmd, "'%s' -n -V '%s'", fsck, img);
        int rc = run(cmd, out, sizeof out);
        if (rc) hxtests_note("%s\n%s", cmd, out);
        HXCHECK_EQ_INT(0, rc);
    }
    if (ss != 512) return;   /* mtools reads 512-byte sectors */
    snprintf(cmd, sizeof cmd, "'%s' -i '%s%s' '::/docs/new name.txt'", mtype, img, at);
    int rc = run(cmd, out, sizeof out);
    if (rc) hxtests_note("%s\n%s", cmd, out);
    HXCHECK_EQ_INT(0, rc);
    HXCHECK_EQ_STR("renamed\n", out);
    snprintf(cmd, sizeof cmd, "'%s' -i '%s%s' '::/docs/Nested Directory With Long Name/caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac.txt'",
             mtype, img, at);
    HXCHECK_EQ_INT(0, run(cmd, out, sizeof out));
    HXCHECK_EQ_STR("unicode\n", out);

    /* big.bin byte for byte, through mtools */
    char copy[1024];
    img_path(copy, sizeof copy, "big-copy.bin");
    const char *mcopy = need("mcopy");
    snprintf(cmd, sizeof cmd, "'%s' -n -o -i '%s%s' '::/big.bin' '%s'", mcopy, img, at, copy);
    rc = run(cmd, out, sizeof out);
    if (rc) hxtests_note("%s\n%s", cmd, out);
    HXREQUIRE_EQ_INT(0, rc);
    FILE *fp = hxtests_fopen(copy, "rb");
    HXREQUIRE(fp != NULL);
    static uint8_t back[sizeof g_big + 1];
    size_t got = fread(back, 1, sizeof back, fp);
    fclose(fp);
    HXCHECK_EQ_UINT(sizeof g_big, got);
    HXCHECK_EQ_MEM(g_big, back, sizeof g_big);
}

HXTEST(fat12_ours_then_tools) {
    if (!HXFAT_FAT12) hxtests_skip("FAT12 is not in this build");
    fat_ours_then_tools(HXFAT_TYPE_FAT12, 8u << 20, 0, 512);
}
HXTEST(fat16_ours_then_tools) {
    if (!HXFAT_FAT16) hxtests_skip("FAT16 is not in this build");
    fat_ours_then_tools(HXFAT_TYPE_FAT16, 32u << 20, 0, 512);
}
HXTEST(fat32_ours_then_tools) {
    if (!HXFAT_FAT32) hxtests_skip("FAT32 is not in this build");
    fat_ours_then_tools(HXFAT_TYPE_FAT32, 48u << 20, 0, 512);
}
HXTEST(fat32_partitioned_ours_then_tools) {
    if (!HXFAT_FAT32) hxtests_skip("FAT32 is not in this build");
    fat_ours_then_tools(HXFAT_TYPE_FAT32, 64u << 20, 1, 512);
}
HXTEST(fat32_4k_sectors_ours_then_fsck) {
    if (!HXFAT_FAT32) hxtests_skip("FAT32 is not in this build");
    if (HXFAT_MAX_SECTOR_SIZE < 4096) hxtests_skip("HXFAT_MAX_SECTOR_SIZE is below 4096");
    fat_ours_then_tools(HXFAT_TYPE_FAT32, 300u << 20, 0, 4096);
}

/* ============================================================
 *  FAT: mkfs.fat and mtools write, hxFAT reads (then writes, and
 *  fsck.fat checks that)
 * ============================================================ */

static void fat_tools_then_ours(int bits, uint64_t kib, int spc) {
    const char *mkfs = need("mkfs.fat");
    const char *mcopy = need("mcopy");
    const char *mmd = need("mmd");
    const char *fsck = need("fsck.fat");
    char img[1024], cmd[4096], out[8192], src[1024];
    snprintf(img, sizeof img, "%s/linux-fat%d.img", hxtests_dir(), bits);
    remove(img);
    snprintf(cmd, sizeof cmd, "'%s' -F %d -s %d -n LINUX -C '%s' %llu", mkfs, bits, spc, img, (unsigned long long)kib);
    int rc = run(cmd, out, sizeof out);
    if (rc) hxtests_note("%s\n%s", cmd, out);
    HXREQUIRE_EQ_INT(0, rc);

    static uint8_t data_buf[700000];
    uint8_t *data = data_buf;
    size_t data_n = bits == 12 ? 150000 : sizeof data_buf;   /* 14 copies fit FAT12's 4 MB */
    pattern(data, data_n, (uint32_t)bits);
    img_path(src, sizeof src, "src.bin");
    FILE *fp = hxtests_fopen(src, "wb");
    HXREQUIRE(fp != NULL);
    HXREQUIRE_EQ_UINT(data_n, fwrite(data, 1, data_n, fp));
    fclose(fp);
    snprintf(cmd, sizeof cmd, "'%s' -i '%s' '::/A Directory'", mmd, img);
    HXREQUIRE_EQ_INT(0, run(cmd, out, sizeof out));
    snprintf(cmd, sizeof cmd, "'%s' -i '%s' '%s' '::/A Directory/Linux Wrote This File.bin'", mcopy, img, src);
    HXREQUIRE_EQ_INT(0, run(cmd, out, sizeof out));
    snprintf(cmd, sizeof cmd, "'%s' -i '%s' '%s' '::/SHORT.BIN'", mcopy, img, src);
    HXREQUIRE_EQ_INT(0, run(cmd, out, sizeof out));
    for (int i = 0; i < 12; i++) {
        snprintf(cmd, sizeof cmd, "'%s' -i '%s' '%s' '::/A Directory/copy number %02d of the file'", mcopy, img, src, i);
        HXREQUIRE_EQ_INT(0, run(cmd, out, sizeof out));
    }

    BlockDev bd;
    BlockDevFile bf;
    OK(blockdev_file_open(&bd, &bf, img, 512, 0));
    OK(hxfat_mount(&g_fs, &bd, 0));
    HXREQUIRE_EQ_INT(bits, hxfat_type(&g_fs));
    check_file("a directory/linux wrote this file.bin", data, data_n);
    check_file("short.bin", data, data_n);
    check_file("A Directory/copy number 11 of the file", data, data_n);
    HxFatStat st;
    OK(hxfat_stat(&g_fs, "A Directory/Linux Wrote This File.bin", &st));
    HXCHECK_EQ_STR("Linux Wrote This File.bin", st.name);
    /* now write on it */
    OK(hxfat_unlink(&g_fs, "SHORT.BIN"));
    OK(hxfat_rename(&g_fs, "A Directory/copy number 07 of the file", "moved by hxfat"));
    put_file("A Directory/hxfat wrote this.txt", "hello", 5);
    OK(hxfat_unmount(&g_fs));
    blockdev_file_close(&bf);
    snprintf(cmd, sizeof cmd, "'%s' -n -V '%s'", fsck, img);
    rc = run(cmd, out, sizeof out);
    if (rc) hxtests_note("%s\n%s", cmd, out);
    HXCHECK_EQ_INT(0, rc);
}

HXTEST(fat12_tools_then_ours) {
    if (!HXFAT_FAT12) hxtests_skip("FAT12 is not in this build");
    fat_tools_then_ours(12, 4096, 4);
}
HXTEST(fat16_tools_then_ours) {
    if (!HXFAT_FAT16) hxtests_skip("FAT16 is not in this build");
    fat_tools_then_ours(16, 32768, 1);
}
HXTEST(fat32_tools_then_ours) {
    if (!HXFAT_FAT32) hxtests_skip("FAT32 is not in this build");
    fat_tools_then_ours(32, 49152, 1);
}

#endif /* HXFAT_ANY_FAT */

/* ============================================================
 *  exFAT: hxFAT formats and writes, fsck.exfat checks; mkfs.exfat
 *  formats, hxFAT writes, fsck.exfat checks
 * ============================================================ */

#if HXFAT_EXFAT

static void exfat_fsck(const char *img) {
    const char *fsck = need("fsck.exfat");
    char cmd[4096], out[16384];
    snprintf(cmd, sizeof cmd, "'%s' -n -v '%s'", fsck, img);
    int rc = run(cmd, out, sizeof out);
    if (rc) hxtests_note("%s\n%s", cmd, out);
    HXCHECK_EQ_INT(0, rc);
}

static void exfat_check_content(void) {
    check_file("big.bin", g_big, sizeof g_big);
    check_file("docs/new name.txt", "renamed\n", 8);
    check_file("DOCS/NESTED DIRECTORY WITH LONG NAME/CAF\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac.TXT", "unicode\n", 8);
}

HXTEST(exfat_ours_then_fsck) {
    char img[1024];
    img_path(img, sizeof img, "ours-exfat.img");
    BlockDev bd;
    BlockDevFile bf;
    OK(blockdev_file_open(&bd, &bf, img, 512, 64u << 20));
    HxFatMkfsOpts o = { HXFAT_TYPE_EXFAT, 0, "HXFAT", 0xBEEF, 0 };
    OK(hxfat_mkfs(&bd, &o, g_work, sizeof g_work));
    blockdev_file_close(&bf);
    exfat_fsck(img);                       /* fresh from mkfs */
    OK(blockdev_file_open(&bd, &bf, img, 512, 0));
    OK(hxfat_mount(&g_fs, &bd, 0));
    workload();
    OK(hxfat_unmount(&g_fs));
    blockdev_file_close(&bf);
    exfat_fsck(img);
    OK(blockdev_file_open(&bd, &bf, img, 512, 0));
    OK(hxfat_mount(&g_fs, &bd, 0));
    exfat_check_content();
    OK(hxfat_unmount(&g_fs));
    blockdev_file_close(&bf);
}

static void exfat_tools_then_ours(const char *args, const char *tag) {
    const char *mkfs = need("mkfs.exfat");
    char img[1024], cmd[4096], out[8192];
    snprintf(img, sizeof img, "%s/linux-exfat-%s.img", hxtests_dir(), tag);
    BlockDev bd;
    BlockDevFile bf;
    OK(blockdev_file_open(&bd, &bf, img, 512, 96u << 20));
    blockdev_file_close(&bf);
    snprintf(cmd, sizeof cmd, "'%s' %s -L LINUX '%s'", mkfs, args, img);
    int rc = run(cmd, out, sizeof out);
    if (rc) hxtests_note("%s\n%s", cmd, out);
    HXREQUIRE_EQ_INT(0, rc);
    OK(blockdev_file_open(&bd, &bf, img, 512, 0));
    OK(hxfat_mount(&g_fs, &bd, 0));
    HXREQUIRE_EQ_INT(HXFAT_TYPE_EXFAT, hxfat_type(&g_fs));
    workload();
    OK(hxfat_unmount(&g_fs));
    blockdev_file_close(&bf);
    exfat_fsck(img);
    OK(blockdev_file_open(&bd, &bf, img, 512, 0));
    OK(hxfat_mount(&g_fs, &bd, 0));
    exfat_check_content();
    /* Linux's mkfs writes the full up-case table: non-ASCII folds. */
    HxFatStat st;
    OK(hxfat_stat(&g_fs, "docs/nested directory with long name/CAF\xc3\x89 \xe6\x97\xa5\xe6\x9c\xac.txt", &st));
    OK(hxfat_unmount(&g_fs));
    blockdev_file_close(&bf);
}

HXTEST(exfat_tools_then_ours) { exfat_tools_then_ours("", "default"); }
HXTEST(exfat_tools_then_ours_4k_clusters) { exfat_tools_then_ours("-c 4K", "4k"); }
HXTEST(exfat_tools_then_ours_packed_bitmap) { exfat_tools_then_ours("--pack-bitmap -c 128K", "packed"); }

HXTEST(exfat_4k_sectors_ours_then_fsck) {
    if (HXFAT_MAX_SECTOR_SIZE < 4096) hxtests_skip("HXFAT_MAX_SECTOR_SIZE is below 4096");
    char img[1024];
    img_path(img, sizeof img, "ours-exfat-4k.img");
    BlockDev bd;
    BlockDevFile bf;
    OK(blockdev_file_open(&bd, &bf, img, 4096, 64u << 20));
    HxFatMkfsOpts o = { HXFAT_TYPE_EXFAT, 0, NULL, 0, 0 };
    OK(hxfat_mkfs(&bd, &o, g_work, sizeof g_work));
    OK(hxfat_mount(&g_fs, &bd, 0));
    workload();
    OK(hxfat_unmount(&g_fs));
    blockdev_file_close(&bf);
    exfat_fsck(img);
}

#endif /* HXFAT_EXFAT */

HXTESTS_MAIN()
