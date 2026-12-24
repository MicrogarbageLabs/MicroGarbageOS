/* ============================================================
 *  blockdev.h — the block-device seam
 *
 *  A BlockDev is a disk as a filesystem sees it: numbered sectors
 *  of one fixed size, read and written in runs. The caller fills in
 *  the vtable (same caller-supplied-vtable pattern as
 *  VmHostTransport), so one filesystem driver — hxFAT — runs on a
 *  RAM disk, an image file on the host, or an SD card.
 *
 *  Backends in the tree:
 *    blockdev_from_trash()  a trashdrive RAM disk (512-byte sectors)
 *    blockdev_file_open()   an image file (host builds only; tests,
 *                           and poking at real card images)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#ifndef GARBAGE_BLOCKDEV_H
#define GARBAGE_BLOCKDEV_H

#include <stdint.h>
#include <stddef.h>

#include "storage/trashdrive.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BlockDev {
    void *ctx;
    /* Read or write `count` sectors starting at `lba`. 0 or -errno
     * (Linux numbers: -5 EIO, -22 EINVAL, ...). */
    int (*read)(void *ctx, uint64_t lba, void *buf, uint32_t count);
    int (*write)(void *ctx, uint64_t lba, const void *buf, uint32_t count);
    /* Make every completed write durable. NULL: writes already are. */
    int (*sync)(void *ctx);
    uint32_t sector_size;      /* a power of two, 512..4096 */
    uint64_t sector_count;
} BlockDev;

/* A BlockDev over a trashdrive. `td` must outlive `bd`. 0, or -22
 * (EINVAL) for a NULL argument. */
int blockdev_from_trash(BlockDev *bd, TrashDrive *td);

/* ---- Image files (host builds only) ------------------------ */

typedef struct BlockDevFile {
    void    *fp;               /* FILE * */
    uint32_t sector_size;
} BlockDevFile;

/* Open an existing image file as a BlockDev with the given sector
 * size; its length is truncated down to whole sectors. With
 * `create_bytes` > 0 the file is created (or replaced) at that size
 * first. 0 or -errno. Close with blockdev_file_close. */
int  blockdev_file_open(BlockDev *bd, BlockDevFile *f, const char *path,
                        uint32_t sector_size, uint64_t create_bytes);
void blockdev_file_close(BlockDevFile *f);

#ifdef __cplusplus
}
#endif

#endif /* GARBAGE_BLOCKDEV_H */
