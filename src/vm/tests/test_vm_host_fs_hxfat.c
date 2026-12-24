/* Tests for vm_host_fs's hxFAT backend: a FAT (or, in the exFAT
 * build, exFAT) volume on a RAM disk mounted as /sd0, driven through
 * the file syscalls exactly as a guest would.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "vm_host_fs_hxfat"
#include "hxtests.h"

#include "vm/vm_system.h"
#include "vm/vm_host_stdio.h"
#include "vm/vm_host_fs.h"
#include "vm/vm_ecall.h"
#include "vm/vm_core.h"
#include "storage/hxfat.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================
 *  Fixture: a RAM disk, formatted and mounted with hxFAT, as /sd0
 * ============================================================ */

#define SHARED_BYTES (32 * 1024)
#define LOCAL_BYTES  (256 * 1024)
#define DISK_BYTES   (8u << 20)
#define DATA_BYTES   (16 * 1024)

static uint8_t g_shared[SHARED_BYTES];
static uint8_t g_local[LOCAL_BYTES];
static uint8_t g_data[DATA_BYTES];
static uint8_t g_work[8192];
static uint8_t *g_disk;

static VmSystem g_sys;
static VmCpu    g_cpu;
static HxFat    g_sd;
static BlockDev g_bd;

static int ram_read(void *ctx, uint64_t lba, void *buf, uint32_t n) {
    (void)ctx;
    if ((lba + n) * 512 > DISK_BYTES) return -5;
    memcpy(buf, g_disk + lba * 512, (size_t)n * 512);
    return 0;
}

static int ram_write(void *ctx, uint64_t lba, const void *buf, uint32_t n) {
    (void)ctx;
    if ((lba + n) * 512 > DISK_BYTES) return -5;
    memcpy(g_disk + lba * 512, buf, (size_t)n * 512);
    return 0;
}

static void fixture_init(unsigned mount_flags) {
    vm_host_fs_reset();
    if (!g_disk) g_disk = (uint8_t *)malloc(DISK_BYTES);
    HXREQUIRE(g_disk != NULL);
    memset(g_disk, 0, DISK_BYTES);
    memset(&g_bd, 0, sizeof g_bd);
    g_bd.read = ram_read;
    g_bd.write = ram_write;
    g_bd.sector_size = 512;
    g_bd.sector_count = DISK_BYTES / 512;
    HxFatMkfsOpts o = { 0, 0, "SD0", 0, 1 };   /* the build's pick, with an MBR, like a card */
    HXREQUIRE_EQ_INT(0, hxfat_mkfs(&g_bd, &o, g_work, sizeof g_work));
    HXREQUIRE_EQ_INT(0, hxfat_mount(&g_sd, &g_bd, mount_flags));

    VmSystemConfig cfg = {
        .shared_storage      = g_shared,
        .shared_storage_size = SHARED_BYTES,
        .local_storage       = g_local,
        .local_storage_size  = LOCAL_BYTES,
        .max_vms             = 2,
        .spawn_data_kb       = 16,
    };
    HXREQUIRE(vm_system_init(&g_sys, &cfg));
    HXREQUIRE(vm_host_install_stdio(&g_sys));
    HXREQUIRE(vm_host_install_fs(&g_sys));
    HXREQUIRE(vm_host_fs_mount_hxfat("sd0", &g_sd));

    vm_init(&g_cpu, 99);
    g_cpu.regions[2].base     = g_data;
    g_cpu.regions[2].length   = sizeof g_data;
    g_cpu.regions[2].writable = true;
}

static void fixture_teardown(void) {
    vm_host_fs_reset();                 /* closes /sd0's fds, drops the mount */
    HXCHECK_EQ_INT(0, hxfat_unmount(&g_sd));
    vm_system_destroy(&g_sys);
}

/* Guest strings and buffers live in the data region at 0x80000000. */
static uint32_t gstr(const char *s, uint32_t off) {
    memcpy(g_data + off, s, strlen(s) + 1);
    return 0x80000000u + off;
}
static uint32_t gbuf(uint32_t off) { return 0x80000000u + off; }

static int32_t sys(uint32_t num, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    g_cpu.regs[VM_REG_A0] = a0;
    g_cpu.regs[VM_REG_A1] = a1;
    g_cpu.regs[VM_REG_A2] = a2;
    g_cpu.regs[VM_REG_A3] = a3;
    g_cpu.regs[VM_REG_A7] = num;
    vm_ecall_dispatch(g_sys.ecall_router, &g_cpu, &g_sys);
    return (int32_t)g_cpu.regs[VM_REG_A0];
}

static int32_t g_open(const char *path, uint32_t flags) {
    return sys(SYS_OPENAT, (uint32_t)VM_AT_FDCWD, gstr(path, 0), flags, 0);
}

/* Write `n` bytes from host memory through fd. */
static int32_t g_write(int32_t fd, const void *src, uint32_t n) {
    memcpy(g_data + 1024, src, n);
    return sys(SYS_WRITE, (uint32_t)fd, gbuf(1024), n, 0);
}

static int32_t g_read(int32_t fd, void *dst, uint32_t n) {
    int32_t r = sys(SYS_READ, (uint32_t)fd, gbuf(1024), n, 0);
    if (r > 0) memcpy(dst, g_data + 1024, (size_t)r);
    return r;
}

/* Collect a directory's names, "a,b,c," in readdir order. */
static void list_dir(const char *path, char *out, size_t cap) {
    int32_t fd = g_open(path, VM_O_RDONLY | VM_O_DIRECTORY);
    HXREQUIRE(fd >= 3);
    out[0] = 0;
    for (;;) {
        int32_t r = sys(SYS_READDIR, (uint32_t)fd, gbuf(512), 0, 0);
        HXREQUIRE(r >= 0);
        if (r == 1) break;
        const VmDirent *d = (const VmDirent *)(g_data + 512);
        strncat(out, d->name, cap - strlen(out) - 2);
        strcat(out, d->type == VM_DT_DIR ? "/," : ",");
    }
    HXREQUIRE_EQ_INT(0, sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0));
}

/* ============================================================
 *  Tests
 * ============================================================ */

HXTEST(write_close_read_back) {
    fixture_init(0);
    int32_t fd = g_open("/sd0/Hello World.txt", VM_O_WRONLY | VM_O_CREAT | VM_O_TRUNC);
    HXREQUIRE(fd >= 3);
    HXCHECK_EQ_INT(13, g_write(fd, "hello, sd0!\r\n", 13));
    HXCHECK_EQ_INT(0, sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0));

    fd = g_open("/sd0/hello world.TXT", VM_O_RDONLY);         /* FAT folds case */
    HXREQUIRE(fd >= 3);
    char buf[64] = {0};
    HXCHECK_EQ_INT(13, g_read(fd, buf, sizeof buf));
    HXCHECK_EQ_MEM("hello, sd0!\r\n", buf, 13);
    HXCHECK_EQ_INT(0, g_read(fd, buf, sizeof buf));
    HXCHECK_EQ_INT(-VM_EBADF, sys(SYS_WRITE, (uint32_t)fd, gbuf(1024), 1, 0));
    HXCHECK_EQ_INT(0, sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0));

    /* It's really on the volume, under its own name. */
    HxFatStat st;
    HXCHECK_EQ_INT(0, hxfat_stat(&g_sd, "Hello World.txt", &st));
    HXCHECK_EQ_STR("Hello World.txt", st.name);
    HXCHECK_EQ_UINT(13, st.size);
    fixture_teardown();
}

HXTEST(lseek_append_and_flags) {
    fixture_init(0);
    int32_t fd = g_open("/sd0/f.bin", VM_O_RDWR | VM_O_CREAT);
    HXREQUIRE(fd >= 3);
    HXCHECK_EQ_INT(10, g_write(fd, "0123456789", 10));
    HXCHECK_EQ_INT(4, sys(SYS_LSEEK, (uint32_t)fd, 4, VM_SEEK_SET, 0));
    HXCHECK_EQ_INT(2, g_write(fd, "ab", 2));
    HXCHECK_EQ_INT(10, sys(SYS_LSEEK, (uint32_t)fd, 0, VM_SEEK_END, 0));
    HXCHECK_EQ_INT(8, sys(SYS_LSEEK, (uint32_t)fd, (uint32_t)-2, VM_SEEK_CUR, 0));
    HXCHECK_EQ_INT(-VM_EINVAL, sys(SYS_LSEEK, (uint32_t)fd, 0, 7, 0));
    HXCHECK_EQ_INT(0, sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0));

    fd = g_open("/sd0/f.bin", VM_O_WRONLY | VM_O_APPEND);
    HXREQUIRE(fd >= 3);
    HXCHECK_EQ_INT(1, g_write(fd, "!", 1));
    HXCHECK_EQ_INT(0, sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0));
    fd = g_open("/sd0/f.bin", VM_O_RDONLY);
    char buf[32] = {0};
    HXCHECK_EQ_INT(11, g_read(fd, buf, sizeof buf));
    HXCHECK_EQ_MEM("0123ab6789!", buf, 11);
    HXCHECK_EQ_INT(0, sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0));

    HXCHECK_EQ_INT(-VM_EEXIST, g_open("/sd0/f.bin", VM_O_RDWR | VM_O_CREAT | VM_O_EXCL));
    HXCHECK_EQ_INT(-VM_ENOENT, g_open("/sd0/missing", VM_O_RDONLY));
    HXCHECK_EQ_INT(-VM_EISDIR, g_open("/sd0", VM_O_RDONLY));
    fd = g_open("/sd0/f.bin", VM_O_WRONLY | VM_O_TRUNC);
    HXCHECK_EQ_INT(0, sys(SYS_LSEEK, (uint32_t)fd, 0, VM_SEEK_END, 0));
    HXCHECK_EQ_INT(0, sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0));
    fixture_teardown();
}

HXTEST(mkdir_readdir_unlink) {
    fixture_init(0);
    HXCHECK_EQ_INT(0, sys(SYS_MKDIRAT, (uint32_t)VM_AT_FDCWD, gstr("/sd0/Music", 0), 0, 0));
    HXCHECK_EQ_INT(0, sys(SYS_MKDIRAT, (uint32_t)VM_AT_FDCWD, gstr("/sd0/Music/Albums", 0), 0, 0));
    HXCHECK_EQ_INT(-VM_EEXIST, sys(SYS_MKDIRAT, (uint32_t)VM_AT_FDCWD, gstr("/sd0/music", 0), 0, 0));
    int32_t fd = g_open("/sd0/Music/track one.wav", VM_O_WRONLY | VM_O_CREAT);
    HXCHECK_EQ_INT(4, g_write(fd, "RIFF", 4));
    sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0);

    char names[512];
    list_dir("/sd0/Music", names, sizeof names);
    HXCHECK_EQ_STR("Albums/,track one.wav,", names);
    list_dir("/sd0", names, sizeof names);
    HXCHECK_EQ_STR("Music/,", names);
    /* the root listing shows the mount */
    list_dir("/", names, sizeof names);
    HXCHECK(strstr(names, "sd0/,") != NULL);

    /* readdir's size field */
    fd = g_open("/sd0/Music", VM_O_RDONLY | VM_O_DIRECTORY);
    const VmDirent *d = (const VmDirent *)(g_data + 512);
    while (sys(SYS_READDIR, (uint32_t)fd, gbuf(512), 0, 0) == 0)
        if (d->type == VM_DT_REG) HXCHECK_EQ_UINT(4, d->size);
    sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0);

    /* unlink is for files, AT_REMOVEDIR for directories */
    uint32_t dir = gstr("/sd0/Music", 0);
    HXCHECK_EQ_INT(-VM_EISDIR, sys(SYS_UNLINKAT, (uint32_t)VM_AT_FDCWD, dir, 0, 0));
    HXCHECK_EQ_INT(-VM_ENOTEMPTY, sys(SYS_UNLINKAT, (uint32_t)VM_AT_FDCWD, dir, VM_AT_REMOVEDIR, 0));
    uint32_t file = gstr("/sd0/Music/track one.wav", 0);
    HXCHECK_EQ_INT(-VM_ENOTDIR, sys(SYS_UNLINKAT, (uint32_t)VM_AT_FDCWD, file, VM_AT_REMOVEDIR, 0));
    HXCHECK_EQ_INT(0, sys(SYS_UNLINKAT, (uint32_t)VM_AT_FDCWD, file, 0, 0));
    HXCHECK_EQ_INT(0, sys(SYS_UNLINKAT, (uint32_t)VM_AT_FDCWD, gstr("/sd0/Music/Albums", 0), VM_AT_REMOVEDIR, 0));
    HXCHECK_EQ_INT(0, sys(SYS_UNLINKAT, (uint32_t)VM_AT_FDCWD, gstr("/sd0/Music", 0), VM_AT_REMOVEDIR, 0));
    list_dir("/sd0", names, sizeof names);
    HXCHECK_EQ_STR("", names);
    fixture_teardown();
}

HXTEST(long_names_cut_at_a_character) {
    fixture_init(0);
    /* 62 ASCII bytes, then "é" (2 bytes) straddling VmDirent's
     * 63-byte limit, then more. */
    char name[128] = "/sd0/";
    for (int i = 0; i < 62; i++) strcat(name, "x");
    strcat(name, "\xc3\xa9tail");
    int32_t fd = g_open(name, VM_O_WRONLY | VM_O_CREAT);
    HXREQUIRE(fd >= 3);
    sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0);
    char names[256];
    list_dir("/sd0", names, sizeof names);
    /* 62 x's: the é would have reached byte 64, so it's dropped whole */
    HXCHECK_EQ_UINT(62 + 1, strlen(names));
    fixture_teardown();
}

HXTEST(read_only_volume) {
    fixture_init(0);
    int32_t fd = g_open("/sd0/keep.txt", VM_O_WRONLY | VM_O_CREAT);
    g_write(fd, "kept", 4);
    sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0);
    fixture_teardown();

    /* Remount the same disk read-only (without reformatting it). */
    vm_host_fs_reset();
    HXREQUIRE_EQ_INT(0, hxfat_mount(&g_sd, &g_bd, HXFAT_MOUNT_RDONLY));
    VmSystemConfig cfg = { .shared_storage = g_shared, .shared_storage_size = SHARED_BYTES,
                           .local_storage = g_local, .local_storage_size = LOCAL_BYTES,
                           .max_vms = 2, .spawn_data_kb = 16 };
    HXREQUIRE(vm_system_init(&g_sys, &cfg));
    HXREQUIRE(vm_host_install_stdio(&g_sys));
    HXREQUIRE(vm_host_install_fs(&g_sys));
    HXREQUIRE(vm_host_fs_mount_hxfat("sd0", &g_sd));
    fd = g_open("/sd0/keep.txt", VM_O_RDONLY);
    char buf[8] = {0};
    HXCHECK_EQ_INT(4, g_read(fd, buf, sizeof buf));
    HXCHECK_EQ_MEM("kept", buf, 4);
    sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0);
    HXCHECK_EQ_INT(-VM_EROFS, g_open("/sd0/keep.txt", VM_O_RDWR));
    HXCHECK_EQ_INT(-VM_EROFS, g_open("/sd0/new.txt", VM_O_WRONLY | VM_O_CREAT));
    HXCHECK_EQ_INT(-VM_EROFS, sys(SYS_MKDIRAT, (uint32_t)VM_AT_FDCWD, gstr("/sd0/d", 0), 0, 0));
    HXCHECK_EQ_INT(-VM_EROFS, sys(SYS_UNLINKAT, (uint32_t)VM_AT_FDCWD, gstr("/sd0/keep.txt", 0), 0, 0));
    fixture_teardown();
}

HXTEST(unmount_closes_open_files) {
    fixture_init(0);
    int32_t fd = g_open("/sd0/open.txt", VM_O_WRONLY | VM_O_CREAT);
    HXREQUIRE(fd >= 3);
    HXCHECK_EQ_INT(5, g_write(fd, "12345", 5));
    /* The size is still only in the fd; unmounting must write it. */
    HXREQUIRE(vm_host_fs_unmount("sd0"));
    HXCHECK_EQ_INT(-VM_EBADF, sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0));
    HXCHECK_EQ_INT(0, hxfat_unmount(&g_sd));
    HXREQUIRE_EQ_INT(0, hxfat_mount(&g_sd, &g_bd, 0));
    HxFatStat st;
    HXCHECK_EQ_INT(0, hxfat_stat(&g_sd, "open.txt", &st));
    HXCHECK_EQ_UINT(5, st.size);
    HXCHECK(!vm_host_fs_mount_hxfat("bad/name", &g_sd));
    HxFat unmounted;
    memset(&unmounted, 0, sizeof unmounted);
    HXCHECK(!vm_host_fs_mount_hxfat("sd1", &unmounted));
    fixture_teardown();
}

static int32_t g_rename(const char *from, const char *to) {
    return sys(SYS_RENAMEAT, (uint32_t)VM_AT_FDCWD, gstr(from, 0), (uint32_t)VM_AT_FDCWD, gstr(to, 512));
}

HXTEST(renameat_on_sd0) {
    fixture_init(0);
    int32_t fd = g_open("/sd0/draft.txt", VM_O_WRONLY | VM_O_CREAT);
    HXCHECK_EQ_INT(5, g_write(fd, "draft", 5));
    sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0);
    fd = g_open("/sd0/final.txt", VM_O_WRONLY | VM_O_CREAT);
    HXCHECK_EQ_INT(3, g_write(fd, "old", 3));
    sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0);
    HXCHECK_EQ_INT(0, sys(SYS_MKDIRAT, (uint32_t)VM_AT_FDCWD, gstr("/sd0/Projects", 0), 0, 0));
    HXCHECK_EQ_INT(0, sys(SYS_MKDIRAT, (uint32_t)VM_AT_FDCWD, gstr("/sd0/Archive", 0), 0, 0));

    /* rename, to a long name */
    HXCHECK_EQ_INT(0, g_rename("/sd0/draft.txt", "/sd0/A Much Longer Name.txt"));
    /* replace an existing file */
    HXCHECK_EQ_INT(0, g_rename("/sd0/A Much Longer Name.txt", "/sd0/final.txt"));
    fd = g_open("/sd0/final.txt", VM_O_RDONLY);
    char buf[8] = {0};
    HXCHECK_EQ_INT(5, g_read(fd, buf, sizeof buf));
    HXCHECK_EQ_MEM("draft", buf, 5);
    /* a file a guest has open can't move */
    HXCHECK_EQ_INT(-VM_EBUSY, g_rename("/sd0/final.txt", "/sd0/moved.txt"));
    sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0);
    /* into a directory, and a whole directory */
    HXCHECK_EQ_INT(0, g_rename("/sd0/final.txt", "/sd0/Projects/final.txt"));
    HXCHECK_EQ_INT(0, g_rename("/sd0/Projects", "/sd0/Archive/Projects 2026"));
    HXCHECK_EQ_INT(-VM_EINVAL, g_rename("/sd0/Archive", "/sd0/Archive/Projects 2026/x"));
    HXCHECK_EQ_INT(-VM_ENOENT, g_rename("/sd0/nothing", "/sd0/x"));
    HXCHECK_EQ_INT(-VM_ENOENT, g_rename("/sd0/Archive", "/nomount/x"));
    char names[256];
    list_dir("/sd0", names, sizeof names);
    HXCHECK_EQ_STR("Archive/,", names);
    list_dir("/sd0/archive/projects 2026", names, sizeof names);
    HXCHECK_EQ_STR("final.txt,", names);
    fd = g_open("/sd0/Archive/Projects 2026/final.txt", VM_O_RDONLY);
    HXCHECK_EQ_INT(5, g_read(fd, buf, sizeof buf));
    sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0);
    fixture_teardown();

    /* read-only: refused */
    fixture_init(HXFAT_MOUNT_RDONLY);
    HXCHECK_EQ_INT(-VM_EROFS, g_rename("/sd0/a", "/sd0/b"));
    fixture_teardown();
}

HXTEST(reset_closes_open_files) {
    fixture_init(0);
    int32_t fd = g_open("/sd0/pending.txt", VM_O_WRONLY | VM_O_CREAT);
    HXCHECK_EQ_INT(7, g_write(fd, "pending", 7));
    vm_host_fs_reset();                 /* the size must reach the volume */
    HxFatStat st;
    HXCHECK_EQ_INT(0, hxfat_stat(&g_sd, "pending.txt", &st));
    HXCHECK_EQ_UINT(7, st.size);
    HXCHECK(g_sd.open == NULL);
    fixture_teardown();
}

HXTEST(spawn_reads_from_sd0) {
    fixture_init(0);
    int32_t fd = g_open("/sd0/note.elf", VM_O_WRONLY | VM_O_CREAT);
    g_write(fd, "not an ELF at all", 17);
    sys(SYS_CLOSE, (uint32_t)fd, 0, 0, 0);
    /* Read whole from the card, then rejected as an executable. */
    HXCHECK_EQ_INT(-VM_ENOEXEC, sys(SYS_SPAWN_AND_WAIT, gstr("/sd0/note.elf", 0), 0, 0, 0));
    HXCHECK_EQ_INT(-VM_ENOENT, sys(SYS_SPAWN_AND_WAIT, gstr("/sd0/none.elf", 0), 0, 0, 0));
    fixture_teardown();
}

HXTESTS_MAIN()
