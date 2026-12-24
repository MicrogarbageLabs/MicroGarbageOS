/* ============================================================
 *  hxfat.h — hxFAT: a native FAT12/16/32 and exFAT driver
 *
 *  For removable, PC-readable media (SD cards, USB sticks, card
 *  images). A native public-domain implementation: no ChaN FatFs,
 *  no third-party code. It complements trashfs, which stays the
 *  format for always-resident RAM disks.
 *
 *  Which formats are compiled in is chosen at build time in
 *  storage/hxfat_config.h (FAT12/16/32 on, exFAT off by default).
 *  The on-disk details and the design are in docs/fat-design.md.
 *
 *  Shape:
 *    - No malloc. The caller owns the HxFat (its sector cache is
 *      inside it), every HxFatFile and every HxFatDir.
 *    - Disks are BlockDevs (storage/blockdev.h): any sector size
 *      from 512 up to HXFAT_MAX_SECTOR_SIZE.
 *    - A volume is found on a superfloppy (no partition table), in
 *      an MBR, or in a GPT (the first FAT-family partition).
 *    - Paths are UTF-8, '/'-separated, relative to the volume root
 *      (a leading '/' is optional; "." and ".." are resolved by
 *      name). Lookups are case-insensitive: ASCII on FAT, the
 *      volume's own up-case table on exFAT.
 *    - Errors are negative Linux errno values (HXFAT_E* below), so
 *      they pass straight through to guest syscalls.
 *    - One caller at a time per volume: hxFAT takes no locks.
 *
 *  Power loss: there is no journal; robustness comes from write
 *  ordering (allocate before link, unlink before free) and the
 *  volume-dirty flag. File sizes reach the disk on hxfat_sync,
 *  hxfat_fsync, hxfat_close and hxfat_unmount.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#ifndef GARBAGE_HXFAT_H
#define GARBAGE_HXFAT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "storage/blockdev.h"
#include "storage/hxfat_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Errors (negated on return) ----------------------------- */

#define HXFAT_EPERM          1
#define HXFAT_ENOENT         2
#define HXFAT_EIO            5
#define HXFAT_EBADF          9
#define HXFAT_EACCES        13
#define HXFAT_EBUSY         16
#define HXFAT_EEXIST        17
#define HXFAT_ENOTDIR       20
#define HXFAT_EISDIR        21
#define HXFAT_EINVAL        22
#define HXFAT_EFBIG         27
#define HXFAT_ENOSPC        28
#define HXFAT_EROFS         30
#define HXFAT_ENAMETOOLONG  36
#define HXFAT_ENOTEMPTY     39
#define HXFAT_ENODEV        19   /* no FAT-family volume on the device */
#define HXFAT_ENOTSUP       95   /* a format this build leaves out      */

/* ---- Types --------------------------------------------------- */

enum {
    HXFAT_TYPE_NONE  = 0,
    HXFAT_TYPE_FAT12 = 12,
    HXFAT_TYPE_FAT16 = 16,
    HXFAT_TYPE_FAT32 = 32,
    HXFAT_TYPE_EXFAT = 64,
};

/* Attributes, as stored on disk (FAT and exFAT agree). */
#define HXFAT_ATTR_RDONLY  0x01
#define HXFAT_ATTR_HIDDEN  0x02
#define HXFAT_ATTR_SYSTEM  0x04
#define HXFAT_ATTR_DIR     0x10
#define HXFAT_ATTR_ARCHIVE 0x20

/* Open flags: Linux's values, so syscall flags pass straight in. */
#define HXFAT_O_RDONLY   0x0000
#define HXFAT_O_WRONLY   0x0001
#define HXFAT_O_RDWR     0x0002
#define HXFAT_O_ACCMODE  0x0003
#define HXFAT_O_CREAT    0x0040
#define HXFAT_O_EXCL     0x0080
#define HXFAT_O_TRUNC    0x0200
#define HXFAT_O_APPEND   0x0400

#define HXFAT_SEEK_SET 0
#define HXFAT_SEEK_CUR 1
#define HXFAT_SEEK_END 2

/* Mount flags. */
#define HXFAT_MOUNT_RDONLY 0x01

/* Longest name in UTF-8 bytes (255 UTF-16 units, 3 bytes each). */
#define HXFAT_NAME_MAX 765

/* Wall clock for timestamps: seconds since 1970-01-01, local time
 * (FAT stores local time). Without one, files are stamped
 * 2025-01-01 00:00. */
typedef int64_t (*HxFatClock)(void *ctx);

/* ---- Internal records the public structs carry --------------- */

typedef struct {                 /* a cluster chain */
    uint32_t clus;               /* first cluster; 0 = none (or FAT12/16 root) */
    uint8_t  contig;             /* exFAT NoFatChain: clusters are consecutive */
    uint64_t size;               /* bytes it holds; 0 on a FAT dir = follow the FAT */
} HxFatChain;

typedef struct {                 /* where a directory entry set lives */
    HxFatChain dir;              /* the directory holding it */
    uint32_t   first;            /* index of its first 32-byte entry */
    uint32_t   main;             /* FAT: the short entry; exFAT: the File entry */
    uint8_t    count;            /* entries in the set; 0 = the root (no entry) */
} HxFatLoc;

typedef struct {                 /* a file or directory, as found */
    HxFatChain data;
    HxFatLoc   loc;
    uint64_t   valid;            /* exFAT ValidDataLength; FAT: = data.size */
    uint32_t   mtime;            /* DOS date << 16 | time */
    uint8_t    attr;
} HxFatNode;

typedef struct {
    uint64_t lba;
    uint32_t stamp;
    uint8_t  valid, dirty, kind;
} HxFatCacheTag;

/* ---- The volume ---------------------------------------------- */

typedef struct HxFatFile HxFatFile;

typedef struct HxFat {
    const BlockDev *dev;
    uint8_t  type;               /* HXFAT_TYPE_* */
    uint8_t  rdonly;
    uint8_t  dirty_set;          /* the on-disk dirty flag is set by us */
    uint8_t  was_dirty;          /* it was already set at mount */
    uint8_t  num_fats;
    uint8_t  ss_shift;           /* log2 sector size */
    uint8_t  cs_shift;           /* log2 sectors per cluster */
    uint8_t  fsinfo_dirty;
    uint32_t ss;                 /* sector size */
    uint32_t cbytes;             /* cluster size */
    uint64_t part_lba;           /* first sector of the volume */
    uint64_t fat_lba;            /* first sector of FAT #0 */
    uint32_t fat_sectors;        /* per FAT */
    uint64_t root_lba;           /* FAT12/16 fixed root directory */
    uint32_t root_sectors;
    uint64_t heap_lba;           /* first sector of cluster 2 */
    uint32_t clusters;           /* data clusters: valid numbers 2..clusters+1 */
    uint32_t root_clus;          /* FAT32 / exFAT root directory */
    uint32_t free_count;         /* 0xFFFFFFFF = not known yet */
    uint32_t next_free;          /* allocation hint */
    uint64_t fsinfo_lba;         /* FAT32 FSInfo sector, 0 = none */
    HxFatChain bitmap;           /* exFAT allocation bitmap */
    uint32_t upcase_clus;        /* exFAT up-case table */
    uint32_t upcase_bytes;
    uint16_t upcase_lo[128];     /* its first 128 entries, decoded */
    HxFatClock clock;
    void      *clock_ctx;
    HxFatFile *open;             /* open files, linked */
    uint32_t   tick;
    struct { uint32_t start, idx, clus; } hint;  /* last directory walk */
    HxFatCacheTag tag[HXFAT_CACHE_SECTORS];
    uint8_t  buf[HXFAT_CACHE_SECTORS][HXFAT_MAX_SECTOR_SIZE];
    uint16_t name[260];          /* scratch: a name read from disk (20 LFN entries) */
    uint16_t want[256];          /* scratch: the name being looked up */
    uint16_t name_len;           /* units in name[] after a lookup */
    char     path[HXFAT_PATH_MAX];
} HxFat;

struct HxFatFile {
    HxFat     *fs;
    HxFatFile *next;
    HxFatNode  node;
    uint64_t   pos;
    uint32_t   cur_clus, cur_idx;   /* cluster number at cluster index cur_idx */
    uint16_t   flags;
    uint8_t    dirty;
};

typedef struct {
    HxFat     *fs;
    HxFatChain chain;
    uint32_t   index;
} HxFatDir;

typedef struct {
    char     name[HXFAT_NAME_MAX + 1];   /* UTF-8 */
    uint64_t size;
    int64_t  mtime;                      /* seconds since 1970, local */
    uint8_t  attr;
} HxFatStat;

typedef struct {
    uint8_t  type;
    uint32_t cluster_bytes;
    uint32_t clusters;
    uint32_t free_clusters;
} HxFatStatfs;

/* ---- Volumes ------------------------------------------------- */

/* Find and mount the first FAT-family volume on `dev`. `dev` must
 * outlive the mount. -HXFAT_ENODEV: nothing FAT-like there;
 * -HXFAT_ENOTSUP: a format this build leaves out; -HXFAT_EINVAL: the
 * device's sector size is above HXFAT_MAX_SECTOR_SIZE. */
int hxfat_mount(HxFat *fs, const BlockDev *dev, unsigned flags);

/* Close every open file, write everything back and clear the dirty
 * flag. The HxFat may then be reused. */
int  hxfat_unmount(HxFat *fs);

/* Write every open file's size and every cached sector, then sync
 * the device. */
int  hxfat_sync(HxFat *fs);

void hxfat_set_clock(HxFat *fs, HxFatClock clock, void *ctx);
int  hxfat_statfs(HxFat *fs, HxFatStatfs *out);
int  hxfat_type(const HxFat *fs);

/* ---- Files --------------------------------------------------- */

int hxfat_open(HxFat *fs, HxFatFile *f, const char *path, int flags);
int     hxfat_close(HxFatFile *f);
/* Bytes moved (0 at end of file), or -errno. `len` is capped at
 * INT32_MAX. */
int32_t hxfat_read(HxFatFile *f, void *buf, size_t len);
int32_t hxfat_write(HxFatFile *f, const void *buf, size_t len);
/* The new position, or -errno. Seeking past the end is allowed; a
 * write there fills the gap with zeros. */
int64_t hxfat_seek(HxFatFile *f, int64_t off, int whence);
int64_t hxfat_tell(const HxFatFile *f);
uint64_t hxfat_size(const HxFatFile *f);
int     hxfat_truncate(HxFatFile *f, uint64_t len);
int     hxfat_fsync(HxFatFile *f);

/* ---- Names --------------------------------------------------- */

int hxfat_stat(HxFat *fs, const char *path, HxFatStat *out);
int hxfat_mkdir(HxFat *fs, const char *path);
/* Removes a file or an empty directory. */
int hxfat_unlink(HxFat *fs, const char *path);
/* Moves or renames; an existing file at `to` is replaced. */
int hxfat_rename(HxFat *fs, const char *from, const char *to);
int hxfat_chmod(HxFat *fs, const char *path, uint8_t attr);  /* RDONLY/HIDDEN/SYSTEM/ARCHIVE */

/* ---- Directories --------------------------------------------- */

int hxfat_opendir(HxFat *fs, HxFatDir *d, const char *path);
/* 1 and the next entry ("." and ".." are skipped), 0 at the end, or
 * -errno. */
int hxfat_readdir(HxFatDir *d, HxFatStat *out);

/* ---- Formatting (HXFAT_MKFS) --------------------------------- */

typedef struct {
    uint8_t     type;           /* HXFAT_TYPE_*, 0 = pick by size */
    uint32_t    cluster_bytes;  /* 0 = pick by size */
    const char *label;          /* NULL = none; ASCII, up to 11 chars */
    uint32_t    serial;         /* 0 = derive one */
    uint8_t     partition;      /* 1: write an MBR with one partition at 1 MiB */
} HxFatMkfsOpts;

/* Format `dev`. `work` is scratch of at least one sector (more is
 * faster: it is the batch size for zeroing). Types this build leaves
 * out fail with -HXFAT_ENOTSUP. */
int hxfat_mkfs(const BlockDev *dev, const HxFatMkfsOpts *opts, void *work, size_t work_bytes);

#ifdef __cplusplus
}
#endif

#endif /* GARBAGE_HXFAT_H */
