/* ============================================================
 *  hxfat_config.h — build-time knobs for hxFAT
 *
 *  Which FAT formats are compiled in, and the driver's memory
 *  budget. Override like config.h's GARBAGE_SCHED_MODE: define the
 *  knob before this header is reached (-DHXFAT_EXFAT=1) and the
 *  #ifndef leaves your value alone. A format switched off is not
 *  merely disabled: its code is not in the binary, and mounting
 *  such a volume fails with -HXFAT_ENOTSUP.
 *
 *  Integers only, no dependencies: safe to pull into config.h.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#ifndef GARBAGE_HXFAT_CONFIG_H
#define GARBAGE_HXFAT_CONFIG_H

/* ---- Formats ------------------------------------------------
 *
 * FAT12 / FAT16 / FAT32: on by default. Their long-filename
 * patents have expired.
 *
 * exFAT: OFF by default. Microsoft published the specification in
 * 2019 and Linux carries an in-kernel driver, but Microsoft still
 * holds exFAT patents. The code is public domain like the rest of
 * the tree (CC0 grants no patent licence either way); it is here so
 * the OS's own ecosystem can read SDXC cards and large files
 * without third-party code. Turning it on in a product you sell is
 * your patent question to answer, not this tree's.
 */
#ifndef HXFAT_FAT12
#define HXFAT_FAT12  1
#endif
#ifndef HXFAT_FAT16
#define HXFAT_FAT16  1
#endif
#ifndef HXFAT_FAT32
#define HXFAT_FAT32  1
#endif
#ifndef HXFAT_EXFAT
#define HXFAT_EXFAT  0
#endif

#define HXFAT_ANY_FAT (HXFAT_FAT12 || HXFAT_FAT16 || HXFAT_FAT32)

#if !HXFAT_ANY_FAT && !HXFAT_EXFAT
#error "hxFAT: enable at least one of HXFAT_FAT12, HXFAT_FAT16, HXFAT_FAT32, HXFAT_EXFAT"
#endif

/* ---- Features ----------------------------------------------- */

/* hxfat_mkfs: formatting a volume. 0 leaves it out. */
#ifndef HXFAT_MKFS
#define HXFAT_MKFS   1
#endif

/* ---- Memory -------------------------------------------------
 *
 * Everything lives in the caller's HxFat struct (no malloc):
 * HXFAT_CACHE_SECTORS buffers of HXFAT_MAX_SECTOR_SIZE bytes, plus
 * about 1.3 KB of name and path scratch. The defaults come to about
 * 3.8 KB, which fits an M0+.
 */

/* Largest sector size a device may have: 512, 1024, 2048 or 4096. */
#ifndef HXFAT_MAX_SECTOR_SIZE
#define HXFAT_MAX_SECTOR_SIZE  512
#endif

/* Sector cache entries (write-back, LRU). At least 2. */
#ifndef HXFAT_CACHE_SECTORS
#define HXFAT_CACHE_SECTORS    4
#endif

/* Longest path hxFAT accepts, in bytes, including the NUL. */
#ifndef HXFAT_PATH_MAX
#define HXFAT_PATH_MAX         260
#endif

#if HXFAT_MAX_SECTOR_SIZE != 512 && HXFAT_MAX_SECTOR_SIZE != 1024 && \
    HXFAT_MAX_SECTOR_SIZE != 2048 && HXFAT_MAX_SECTOR_SIZE != 4096
#error "hxFAT: HXFAT_MAX_SECTOR_SIZE must be 512, 1024, 2048 or 4096"
#endif
#if HXFAT_CACHE_SECTORS < 2
#error "hxFAT: HXFAT_CACHE_SECTORS must be at least 2"
#endif

#endif /* GARBAGE_HXFAT_CONFIG_H */
