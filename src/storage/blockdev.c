/* ============================================================
 *  blockdev.c — BlockDev over a trashdrive
 *  See storage/blockdev.h.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "storage/blockdev.h"

static int bd_trash_read(void *ctx, uint64_t lba, void *buf, uint32_t count) {
    return trash_read((const TrashDrive *)ctx, buf, (size_t)lba, count) == TRASH_OK ? 0 : -5;
}

static int bd_trash_write(void *ctx, uint64_t lba, const void *buf, uint32_t count) {
    return trash_write((TrashDrive *)ctx, buf, (size_t)lba, count) == TRASH_OK ? 0 : -5;
}

int blockdev_from_trash(BlockDev *bd, TrashDrive *td) {
    if (!bd || !td) return -22;
    bd->ctx          = td;
    bd->read         = bd_trash_read;
    bd->write        = bd_trash_write;
    bd->sync         = NULL;
    bd->sector_size  = TRASH_SECTOR_SIZE;
    bd->sector_count = trash_sector_count(td);
    return 0;
}
