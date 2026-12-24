/* ============================================================
 *  blockdev_file.c — BlockDev over an image file (host only)
 *  See storage/blockdev.h. Left out of the microcontroller builds.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#if !defined(_WIN32) && !defined(_FILE_OFFSET_BITS)
#define _FILE_OFFSET_BITS 64
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "storage/blockdev.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define bdf_seek(fp, off) _fseeki64((fp), (__int64)(off), SEEK_SET)
#define bdf_tell(fp)      ((int64_t)_ftelli64(fp))
#else
#include <unistd.h>
#define bdf_seek(fp, off) fseeko((fp), (off_t)(off), SEEK_SET)
#define bdf_tell(fp)      ((int64_t)ftello(fp))
#endif

static int bdf_read(void *ctx, uint64_t lba, void *buf, uint32_t count) {
    BlockDevFile *f = (BlockDevFile *)ctx;
    FILE *fp = (FILE *)f->fp;
    if (bdf_seek(fp, lba * f->sector_size) != 0) return -5;
    size_t n = (size_t)count * f->sector_size;
    return fread(buf, 1, n, fp) == n ? 0 : -5;
}

static int bdf_write(void *ctx, uint64_t lba, const void *buf, uint32_t count) {
    BlockDevFile *f = (BlockDevFile *)ctx;
    FILE *fp = (FILE *)f->fp;
    if (bdf_seek(fp, lba * f->sector_size) != 0) return -5;
    size_t n = (size_t)count * f->sector_size;
    return fwrite(buf, 1, n, fp) == n ? 0 : -5;
}

static int bdf_sync(void *ctx) {
    BlockDevFile *f = (BlockDevFile *)ctx;
    return fflush((FILE *)f->fp) == 0 ? 0 : -5;
}

int blockdev_file_open(BlockDev *bd, BlockDevFile *f, const char *path,
                       uint32_t sector_size, uint64_t create_bytes) {
    if (!bd || !f || !path || sector_size < 512 || sector_size > 4096 ||
        (sector_size & (sector_size - 1)))
        return -22;
    FILE *fp;
    if (create_bytes) {
        fp = fopen(path, "w+b");
        if (!fp) return -2;
        /* Size it by writing its last byte; the rest reads as zeros. */
        unsigned char z = 0;
        if (bdf_seek(fp, create_bytes - 1) != 0 || fwrite(&z, 1, 1, fp) != 1) {
            fclose(fp);
            return -5;
        }
    } else {
        fp = fopen(path, "r+b");
        if (!fp) return -2;
    }
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return -5; }
    int64_t len = bdf_tell(fp);
    if (len < (int64_t)sector_size) { fclose(fp); return -22; }

    f->fp          = fp;
    f->sector_size = sector_size;
    bd->ctx          = f;
    bd->read         = bdf_read;
    bd->write        = bdf_write;
    bd->sync         = bdf_sync;
    bd->sector_size  = sector_size;
    bd->sector_count = (uint64_t)len / sector_size;
    return 0;
}

void blockdev_file_close(BlockDevFile *f) {
    if (f && f->fp) {
        fclose((FILE *)f->fp);
        f->fp = NULL;
    }
}
