/* ============================================================
 *  hxfat_internal.h — what hxFAT's source files share
 *
 *  hxfat.c        mount, sector cache, FAT entries, cluster chains,
 *                 paths, files and directories (format dispatch)
 *  hxfat_fat.c    FAT12/16/32: BPB, 8.3 + long-name entries, FSInfo
 *  hxfat_exfat.c  exFAT: boot region, entry sets, up-case table,
 *                 allocation bitmap (only with HXFAT_EXFAT)
 *  hxfat_mkfs.c   formatting (only with HXFAT_MKFS)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#ifndef HXFAT_INTERNAL_H
#define HXFAT_INTERNAL_H

#include "storage/hxfat.h"

#include <string.h>

/* FAT entry values after hxfat_fat_get normalizes them. */
#define HXFAT_FREE 0u
#define HXFAT_EOC  0xFFFFFFFFu
#define HXFAT_BAD  0xFFFFFFF7u

#define HXFAT_UNKNOWN 0xFFFFFFFFu   /* free_count not counted yet */

/* Cache entry kinds, in the order a flush writes them: allocation
 * state first, then data, then the directory entries that point at
 * it (docs/fat-design.md, "Power loss"). */
enum { HXFAT_CK_FAT = 0, HXFAT_CK_BITMAP = 1, HXFAT_CK_DATA = 2, HXFAT_CK_DIR = 3 };

/* hxfat_cget modes. */
enum {
    HXFAT_CG_READ  = 0,   /* load it */
    HXFAT_CG_WRITE = 1,   /* load it and mark it dirty */
    HXFAT_CG_NEW   = 2,   /* don't load: zero it and mark it dirty */
};

/* A directory entry set as hxfat_*dir_next found it. The name is
 * in fs->name, f->nlen units long. */
typedef struct {
    HxFatNode node;
    uint16_t  nlen;
    uint16_t  hash;         /* exFAT: the stream entry's NameHash */
    uint8_t   has_sfn;      /* FAT: sfn holds the 8.3 name */
    uint8_t   sfn[11];
} HxFatFound;

/* ---- Little-endian access ------------------------------------ */

static inline uint16_t hxfat_rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t hxfat_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t hxfat_rd64(const uint8_t *p) {
    return (uint64_t)hxfat_rd32(p) | ((uint64_t)hxfat_rd32(p + 4) << 32);
}
static inline void hxfat_wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void hxfat_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline void hxfat_wr64(uint8_t *p, uint64_t v) {
    hxfat_wr32(p, (uint32_t)v);
    hxfat_wr32(p + 4, (uint32_t)(v >> 32));
}

static inline uint32_t hxfat_log2(uint32_t v) {
    uint32_t n = 0;
    while (v > 1) { v >>= 1; n++; }
    return n;
}

/* ---- Core (hxfat.c) ------------------------------------------ */

uint8_t *hxfat_cget(HxFat *fs, uint64_t lba, int kind, int mode, int *err);
int      hxfat_cache_flush(HxFat *fs);     /* write back all, then sync the device */
int      hxfat_begin_write(HxFat *fs);     /* -EROFS, or set the dirty flag once */

static inline uint32_t hxfat_cb_shift(const HxFat *fs) { return (uint32_t)fs->ss_shift + fs->cs_shift; }
static inline uint64_t hxfat_clus_lba(const HxFat *fs, uint32_t c) {
    return fs->heap_lba + ((uint64_t)(c - 2) << fs->cs_shift);
}
static inline uint32_t hxfat_nclus(const HxFat *fs, uint64_t bytes) {
    return (uint32_t)((bytes + fs->cbytes - 1) >> hxfat_cb_shift(fs));
}
static inline int hxfat_clus_ok(const HxFat *fs, uint32_t c) {
    return c >= 2 && c <= fs->clusters + 1;
}
static inline int hxfat_fixed_root(const HxFat *fs, const HxFatChain *ch) {
    return ch->clus == 0 && (fs->type == HXFAT_TYPE_FAT12 || fs->type == HXFAT_TYPE_FAT16);
}

int hxfat_fat_raw(HxFat *fs, uint32_t c, uint32_t *out, int set, uint32_t val);
int hxfat_fat_get(HxFat *fs, uint32_t c, uint32_t *v);
int hxfat_fat_set(HxFat *fs, uint32_t c, uint32_t v);

/* The sector holding byte `off` of a chain. 0, 1 past its end, or
 * -errno. */
int hxfat_chain_lba(HxFat *fs, const HxFatChain *ch, uint64_t off, uint64_t *lba);
/* The 32-byte entry `index` of a directory. 0, 1 past its end, or
 * -errno. The pointer lives until the next cache call but one. */
int hxfat_dir_entry(HxFat *fs, const HxFatChain *dir, uint32_t index, int mode, uint8_t **out);

/* Append n clusters to a chain whose last cluster is `last` (0 when
 * empty) and which holds `have` clusters. All or nothing. */
int hxfat_chain_extend(HxFat *fs, HxFatChain *ch, uint32_t last, uint32_t have, uint32_t n);
/* Keep the first `keep` of a chain's `total` clusters; free the rest. */
int hxfat_chain_trunc(HxFat *fs, HxFatChain *ch, uint32_t keep, uint32_t total);
int hxfat_zero_cluster(HxFat *fs, uint32_t c);

uint32_t hxfat_now(HxFat *fs);                 /* DOS date << 16 | time */
uint32_t hxfat_dos_from_unix(int64_t t);
int64_t  hxfat_unix_from_dos(uint32_t dos);

/* ---- FAT12/16/32 (hxfat_fat.c) ------------------------------- */

#if HXFAT_ANY_FAT
int  hxfat_fat_probe(const uint8_t *bs, uint32_t ss);
int  hxfat_fat_mount(HxFat *fs, const uint8_t *bs, uint64_t part_lba);
int  hxfat_fat_set_dirty(HxFat *fs, int dirty);
int  hxfat_fat_put_fsinfo(HxFat *fs);
int  hxfat_fatdir_next(HxFat *fs, const HxFatChain *dir, uint32_t *idx, HxFatFound *f);
int  hxfat_fatdir_add(HxFat *fs, HxFatNode *dir, const uint16_t *name, int len, HxFatNode *n);
int  hxfat_fatdir_update(HxFat *fs, const HxFatNode *n);
int  hxfat_fatdir_remove(HxFat *fs, const HxFatLoc *loc);
int  hxfat_fatdir_dots(HxFat *fs, uint32_t clus, uint32_t parent_clus, uint32_t mtime);
int  hxfat_fatdir_set_parent(HxFat *fs, uint32_t clus, uint32_t parent_clus);
int  hxfat_sfn_text(const uint8_t *sfn, uint8_t nt, uint16_t *out);
#endif

/* ---- exFAT (hxfat_exfat.c) ----------------------------------- */

int hxfat_ex_probe(const uint8_t *bs);
#if HXFAT_EXFAT
int      hxfat_ex_mount(HxFat *fs, const uint8_t *bs, uint64_t part_lba);
int      hxfat_ex_set_dirty(HxFat *fs, int dirty);
uint16_t hxfat_ex_upcase(HxFat *fs, uint16_t c);
uint16_t hxfat_ex_name_hash(HxFat *fs, const uint16_t *name, int len);
int      hxfat_ex_bit(HxFat *fs, uint32_t c, int set, int val);   /* bitmap: get, or set to val */
int      hxfat_ex_count_free(HxFat *fs, uint32_t *out);
int      hxfat_exdir_next(HxFat *fs, const HxFatChain *dir, uint32_t *idx, HxFatFound *f);
int      hxfat_exdir_add(HxFat *fs, HxFatNode *dir, const uint16_t *name, int len, HxFatNode *n);
int      hxfat_exdir_update(HxFat *fs, const HxFatNode *n);
int      hxfat_exdir_remove(HxFat *fs, const HxFatLoc *loc);
#endif

/* Grow a directory by one zeroed cluster (and, on exFAT, record its
 * new size in its own entry). */
int hxfat_dir_grow(HxFat *fs, HxFatNode *dir);
/* Find `cnt` consecutive free entries, growing the directory if
 * needed. */
int hxfat_dir_find_free(HxFat *fs, HxFatNode *dir, uint32_t cnt, uint32_t *slot);

#endif /* HXFAT_INTERNAL_H */
