/* ============================================================
 *  hxfat.c — hxFAT core: mount, the sector cache, FAT entries,
 *  cluster chains, paths, files and directories.
 *  See storage/hxfat.h and docs/fat-design.md.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hxfat_internal.h"

/* ============================================================
 *  Sector cache
 * ============================================================ */

static int dev_err(int rc) { return rc < 0 ? rc : -HXFAT_EIO; }

static int cache_put(HxFat *fs, int i) {
    HxFatCacheTag *t = &fs->tag[i];
    const BlockDev *d = fs->dev;
    int rc = d->write(d->ctx, t->lba, fs->buf[i], 1);
    if (rc) return dev_err(rc);
    /* The FAT's mirrors follow FAT #0. */
    if (t->kind == HXFAT_CK_FAT && fs->num_fats > 1 && t->lba >= fs->fat_lba &&
        t->lba < fs->fat_lba + fs->fat_sectors) {
        for (uint32_t k = 1; k < fs->num_fats; k++) {
            rc = d->write(d->ctx, t->lba + (uint64_t)k * fs->fat_sectors, fs->buf[i], 1);
            if (rc) return dev_err(rc);
        }
    }
    t->dirty = 0;
    return 0;
}

uint8_t *hxfat_cget(HxFat *fs, uint64_t lba, int kind, int mode, int *err) {
    int victim = -1;
    uint32_t oldest = 0xFFFFFFFFu;
    fs->tick++;
    for (int i = 0; i < HXFAT_CACHE_SECTORS; i++) {
        HxFatCacheTag *t = &fs->tag[i];
        if (t->valid && t->lba == lba) {
            t->stamp = fs->tick;
            if (mode != HXFAT_CG_READ) t->dirty = 1;
            if (mode == HXFAT_CG_NEW) memset(fs->buf[i], 0, fs->ss);
            if (kind < t->kind) t->kind = (uint8_t)kind;
            return fs->buf[i];
        }
        if (!t->valid) {
            if (victim < 0 || fs->tag[victim].valid) victim = i;
        } else if ((victim < 0 || fs->tag[victim].valid) && t->stamp < oldest) {
            oldest = t->stamp;
            victim = i;
        }
    }
    HxFatCacheTag *t = &fs->tag[victim];
    if (t->valid && t->dirty) {
        int rc = cache_put(fs, victim);
        if (rc) { *err = rc; return NULL; }
    }
    t->valid = 0;
    if (mode == HXFAT_CG_NEW) {
        memset(fs->buf[victim], 0, fs->ss);
    } else {
        int rc = fs->dev->read(fs->dev->ctx, lba, fs->buf[victim], 1);
        if (rc) { *err = dev_err(rc); return NULL; }
    }
    t->valid = 1;
    t->lba   = lba;
    t->kind  = (uint8_t)kind;
    t->dirty = mode != HXFAT_CG_READ;
    t->stamp = fs->tick;
    return fs->buf[victim];
}

static int cache_writeback(HxFat *fs) {
    for (int kind = HXFAT_CK_FAT; kind <= HXFAT_CK_DIR; kind++)
        for (int i = 0; i < HXFAT_CACHE_SECTORS; i++)
            if (fs->tag[i].valid && fs->tag[i].dirty && fs->tag[i].kind == kind) {
                int rc = cache_put(fs, i);
                if (rc) return rc;
            }
    return 0;
}

int hxfat_cache_flush(HxFat *fs) {
    int rc = cache_writeback(fs);
    if (rc) return rc;
    if (fs->dev->sync) {
        rc = fs->dev->sync(fs->dev->ctx);
        if (rc) return dev_err(rc);
    }
    return 0;
}

/* Before I/O that bypasses the cache: a read must see dirty cached
 * sectors, a write makes cached copies stale. */
static int cache_before_direct(HxFat *fs, uint64_t lba, uint32_t n, int writing) {
    for (int i = 0; i < HXFAT_CACHE_SECTORS; i++) {
        HxFatCacheTag *t = &fs->tag[i];
        if (!t->valid || t->lba < lba || t->lba >= lba + n) continue;
        if (writing) {
            t->valid = 0;
            t->dirty = 0;
        } else if (t->dirty) {
            int rc = cache_put(fs, i);
            if (rc) return rc;
        }
    }
    return 0;
}

int hxfat_begin_write(HxFat *fs) {
    if (fs->rdonly) return -HXFAT_EROFS;
    if (fs->dirty_set) return 0;
    fs->dirty_set = 1;
    if (fs->was_dirty) return 0;
    int rc = 0;
#if HXFAT_EXFAT
    if (fs->type == HXFAT_TYPE_EXFAT) rc = hxfat_ex_set_dirty(fs, 1);
#endif
#if HXFAT_ANY_FAT
    if (fs->type != HXFAT_TYPE_EXFAT) rc = hxfat_fat_set_dirty(fs, 1);
#endif
    if (rc) return rc;
    return hxfat_cache_flush(fs);
}

/* ============================================================
 *  FAT entries
 * ============================================================ */

int hxfat_fat_raw(HxFat *fs, uint32_t c, uint32_t *out, int set, uint32_t val) {
    int err = 0, mode = set ? HXFAT_CG_WRITE : HXFAT_CG_READ;
    uint32_t mask = fs->ss - 1;
    uint64_t off;
    uint8_t *p;

    switch (fs->type) {
#if HXFAT_FAT12
    case HXFAT_TYPE_FAT12: {
        off = c + c / 2;
        uint64_t lba = fs->fat_lba + (off >> fs->ss_shift);
        uint32_t o = (uint32_t)(off & mask);
        p = hxfat_cget(fs, lba, HXFAT_CK_FAT, mode, &err);
        if (!p) return err;
        uint8_t *b1;
        if (o == mask) {
            uint8_t *q = hxfat_cget(fs, lba + 1, HXFAT_CK_FAT, mode, &err);
            if (!q) return err;
            b1 = q;
        } else {
            b1 = p + o + 1;
        }
        uint8_t *b0 = p + o;
        uint32_t v = (uint32_t)*b0 | ((uint32_t)*b1 << 8);
        v = (c & 1) ? v >> 4 : v & 0xFFF;
        if (out) *out = v;
        if (set) {
            if (c & 1) {
                *b0 = (uint8_t)((*b0 & 0x0F) | ((val << 4) & 0xF0));
                *b1 = (uint8_t)(val >> 4);
            } else {
                *b0 = (uint8_t)val;
                *b1 = (uint8_t)((*b1 & 0xF0) | ((val >> 8) & 0x0F));
            }
        }
        return 0;
    }
#endif
#if HXFAT_FAT16
    case HXFAT_TYPE_FAT16:
        off = (uint64_t)c * 2;
        p = hxfat_cget(fs, fs->fat_lba + (off >> fs->ss_shift), HXFAT_CK_FAT, mode, &err);
        if (!p) return err;
        p += off & mask;
        if (out) *out = hxfat_rd16(p);
        if (set) hxfat_wr16(p, (uint16_t)val);
        return 0;
#endif
    default:   /* FAT32, exFAT */
        off = (uint64_t)c * 4;
        p = hxfat_cget(fs, fs->fat_lba + (off >> fs->ss_shift), HXFAT_CK_FAT, mode, &err);
        if (!p) return err;
        p += off & mask;
        if (fs->type == HXFAT_TYPE_EXFAT) {
            if (out) *out = hxfat_rd32(p);
            if (set) hxfat_wr32(p, val);
        } else {
            uint32_t v = hxfat_rd32(p);
            if (out) *out = v & 0x0FFFFFFFu;
            if (set) hxfat_wr32(p, (v & 0xF0000000u) | (val & 0x0FFFFFFFu));
        }
        return 0;
    }
}

int hxfat_fat_get(HxFat *fs, uint32_t c, uint32_t *v) {
    if (!hxfat_clus_ok(fs, c)) return -HXFAT_EIO;
    uint32_t r;
    int rc = hxfat_fat_raw(fs, c, &r, 0, 0);
    if (rc) return rc;
    uint32_t bad;
    switch (fs->type) {
    case HXFAT_TYPE_FAT12: bad = 0xFF7; break;
    case HXFAT_TYPE_FAT16: bad = 0xFFF7; break;
    case HXFAT_TYPE_FAT32: bad = 0x0FFFFFF7; break;
    default:               bad = 0xFFFFFFF7; break;
    }
    if (r > bad)       r = HXFAT_EOC;
    else if (r == bad) r = HXFAT_BAD;
    else if (r != 0 && !hxfat_clus_ok(fs, r)) return -HXFAT_EIO;
    *v = r;
    return 0;
}

int hxfat_fat_set(HxFat *fs, uint32_t c, uint32_t v) {
    if (!hxfat_clus_ok(fs, c)) return -HXFAT_EIO;
    if (v == HXFAT_EOC) {
        switch (fs->type) {
        case HXFAT_TYPE_FAT12: v = 0xFFF; break;
        case HXFAT_TYPE_FAT16: v = 0xFFFF; break;
        case HXFAT_TYPE_FAT32: v = 0x0FFFFFFF; break;
        default:               v = 0xFFFFFFFF; break;
        }
    }
    return hxfat_fat_raw(fs, c, NULL, 1, v);
}

/* ============================================================
 *  Cluster chains
 * ============================================================ */

/* The cluster after c, the idx-th of the chain; HXFAT_EOC at its end. */
static int chain_next(HxFat *fs, const HxFatChain *ch, uint32_t c, uint32_t idx, uint32_t *next) {
    if (ch->contig) {
        *next = (idx + 1 < hxfat_nclus(fs, ch->size)) ? c + 1 : HXFAT_EOC;
        if (*next != HXFAT_EOC && !hxfat_clus_ok(fs, *next)) return -HXFAT_EIO;
        return 0;
    }
    int rc = hxfat_fat_get(fs, c, next);
    if (rc) return rc;
    if (*next == HXFAT_FREE || *next == HXFAT_BAD) return -HXFAT_EIO;
    return 0;
}

/* The idx-th cluster of a chain, walking from (from_c, from_idx). */
static int chain_walk(HxFat *fs, const HxFatChain *ch, uint32_t from_c, uint32_t from_idx,
                      uint32_t idx, uint32_t *out) {
    if (ch->contig) {
        if (idx >= hxfat_nclus(fs, ch->size)) return 1;
        *out = ch->clus + idx;
        return hxfat_clus_ok(fs, *out) ? 0 : -HXFAT_EIO;
    }
    uint32_t c = from_c, i = from_idx;
    while (i < idx) {
        uint32_t n;
        int rc = chain_next(fs, ch, c, i, &n);
        if (rc) return rc;
        if (n == HXFAT_EOC) return 1;
        c = n;
        if (++i > fs->clusters) return -HXFAT_EIO;   /* a loop */
    }
    *out = c;
    return 0;
}

int hxfat_chain_lba(HxFat *fs, const HxFatChain *ch, uint64_t off, uint64_t *lba) {
    if (hxfat_fixed_root(fs, ch)) {
        if (off >= ((uint64_t)fs->root_sectors << fs->ss_shift)) return 1;
        *lba = fs->root_lba + (off >> fs->ss_shift);
        return 0;
    }
    if (ch->clus == 0) return 1;
    if (ch->size && off >= ch->size) return 1;
    uint32_t cidx = (uint32_t)(off >> hxfat_cb_shift(fs)), c;
    int rc;
    if (ch->contig) {
        rc = chain_walk(fs, ch, ch->clus, 0, cidx, &c);
    } else {
        uint32_t from_c = ch->clus, from_i = 0;
        if (fs->hint.start == ch->clus && fs->hint.idx <= cidx) {
            from_c = fs->hint.clus;
            from_i = fs->hint.idx;
        }
        rc = chain_walk(fs, ch, from_c, from_i, cidx, &c);
        if (rc == 0) {
            fs->hint.start = ch->clus;
            fs->hint.idx   = cidx;
            fs->hint.clus  = c;
        }
    }
    if (rc) return rc;
    *lba = hxfat_clus_lba(fs, c) + ((off & (fs->cbytes - 1)) >> fs->ss_shift);
    return 0;
}

int hxfat_dir_entry(HxFat *fs, const HxFatChain *dir, uint32_t index, int mode, uint8_t **out) {
    uint64_t off = (uint64_t)index << 5, lba;
    int rc = hxfat_chain_lba(fs, dir, off, &lba);
    if (rc) return rc;
    int err = 0;
    uint8_t *p = hxfat_cget(fs, lba, HXFAT_CK_DIR, mode, &err);
    if (!p) return err;
    *out = p + (off & (fs->ss - 1));
    return 0;
}

/* ---- Allocation ---------------------------------------------- */

static int clus_is_free(HxFat *fs, uint32_t c, int *is_free) {
#if HXFAT_EXFAT
    if (fs->type == HXFAT_TYPE_EXFAT) {
        int b = hxfat_ex_bit(fs, c, 0, 0);
        if (b < 0) return b;
        *is_free = !b;
        return 0;
    }
#endif
    uint32_t v;
    int rc = hxfat_fat_get(fs, c, &v);
    if (rc) return rc;
    *is_free = v == HXFAT_FREE;
    return 0;
}

static int clus_find_free(HxFat *fs, uint32_t from, uint32_t *out) {
    if (!hxfat_clus_ok(fs, from)) from = 2;
    uint32_t c = from;
    for (uint32_t n = 0; n < fs->clusters; n++) {
        int f, rc = clus_is_free(fs, c, &f);
        if (rc) return rc;
        if (f) { *out = c; return 0; }
        if (++c > fs->clusters + 1) c = 2;
    }
    fs->free_count = 0;
    return -HXFAT_ENOSPC;
}

/* Rewrite a contiguous run as an ordinary FAT chain (exFAT, when a
 * file can't grow in place any more). */
static int chain_break_contig(HxFat *fs, HxFatChain *ch, uint32_t last) {
    for (uint32_t c = ch->clus; c < last; c++) {
        int rc = hxfat_fat_set(fs, c, c + 1);
        if (rc) return rc;
    }
    int rc = hxfat_fat_set(fs, last, HXFAT_EOC);
    if (rc) return rc;
    ch->contig = 0;
    return 0;
}

int hxfat_chain_extend(HxFat *fs, HxFatChain *ch, uint32_t last, uint32_t have, uint32_t n) {
    int rc = hxfat_begin_write(fs);
    if (rc) return rc;
    if (fs->free_count != HXFAT_UNKNOWN && fs->free_count < n) return -HXFAT_ENOSPC;
    int ex = fs->type == HXFAT_TYPE_EXFAT;
    uint32_t prev = last, got = 0;
    while (got < n) {
        uint32_t c = 0;
        int f = 0;
        if (prev && prev + 1 <= fs->clusters + 1) {
            rc = clus_is_free(fs, prev + 1, &f);
            if (rc) goto fail;
            if (f) c = prev + 1;
        }
        if (!c) {
            rc = clus_find_free(fs, prev ? prev : fs->next_free, &c);
            if (rc) goto fail;
        }
        if (ch->contig && prev && c != prev + 1) {
            rc = chain_break_contig(fs, ch, prev);
            if (rc) goto fail;
        }
        /* Allocate before linking. */
#if HXFAT_EXFAT
        if (ex) {
            rc = hxfat_ex_bit(fs, c, 1, 1);
            if (rc) goto fail;
        }
#endif
        if (!ch->clus) {
            ch->clus   = c;
            ch->contig = (uint8_t)ex;
        }
        if (!ch->contig) {
            rc = hxfat_fat_set(fs, c, HXFAT_EOC);
            if (!rc && prev) rc = hxfat_fat_set(fs, prev, c);
            if (rc) goto fail;
        }
        if (fs->free_count != HXFAT_UNKNOWN) fs->free_count--;
        fs->fsinfo_dirty = 1;
        fs->next_free = c + 1;
        prev = c;
        got++;
        if (ch->contig) ch->size = (uint64_t)(have + got) << hxfat_cb_shift(fs);
    }
    return 0;
fail:
    if (got) {
        HxFatChain tmp = *ch;
        if (tmp.contig) tmp.size = (uint64_t)(have + got) << hxfat_cb_shift(fs);
        hxfat_chain_trunc(fs, &tmp, have, have + got);
        ch->clus = tmp.clus;
        ch->contig = tmp.contig;
    }
    return rc;
}

static int clus_release(HxFat *fs, uint32_t c) {
    int rc;
#if HXFAT_EXFAT
    if (fs->type == HXFAT_TYPE_EXFAT) {
        rc = hxfat_ex_bit(fs, c, 1, 0);
    } else
#endif
    {
        rc = hxfat_fat_set(fs, c, HXFAT_FREE);
    }
    if (rc) return rc;
    if (fs->free_count != HXFAT_UNKNOWN) fs->free_count++;
    fs->fsinfo_dirty = 1;
    if (c < fs->next_free) fs->next_free = c;
    return 0;
}

int hxfat_chain_trunc(HxFat *fs, HxFatChain *ch, uint32_t keep, uint32_t total) {
    if (!ch->clus) return 0;
    int rc = hxfat_begin_write(fs);
    if (rc) return rc;
    fs->hint.start = 0;
    if (ch->contig) {
        for (uint32_t i = keep; i < total; i++) {
            rc = clus_release(fs, ch->clus + i);
            if (rc) return rc;
        }
    } else {
        uint32_t c = ch->clus;
        if (keep) {
            /* Cut first, then free what hung off the cut. */
            uint32_t lastk;
            rc = chain_walk(fs, ch, ch->clus, 0, keep - 1, &lastk);
            if (rc) return rc < 0 ? rc : 0;
            rc = hxfat_fat_get(fs, lastk, &c);
            if (rc) return rc;
            if (c == HXFAT_EOC) return 0;
            rc = hxfat_fat_set(fs, lastk, HXFAT_EOC);
            if (rc) return rc;
        }
        for (uint32_t steps = 0; c != HXFAT_EOC; steps++) {
            if (!hxfat_clus_ok(fs, c) || steps > fs->clusters) return -HXFAT_EIO;
            uint32_t n;
            rc = hxfat_fat_get(fs, c, &n);
            if (rc) return rc;
            rc = clus_release(fs, c);
            if (rc) return rc;
            if (n == HXFAT_FREE || n == HXFAT_BAD) break;
            c = n;
        }
    }
    if (!keep) {
        ch->clus   = 0;
        ch->contig = 0;
    }
    return 0;
}

int hxfat_zero_cluster(HxFat *fs, uint32_t c) {
    uint64_t lba = hxfat_clus_lba(fs, c);
    for (uint32_t s = 0; s < (1u << fs->cs_shift); s++) {
        int err = 0;
        if (!hxfat_cget(fs, lba + s, HXFAT_CK_DIR, HXFAT_CG_NEW, &err)) return err;
    }
    return 0;
}

/* ============================================================
 *  Time
 * ============================================================ */

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

uint32_t hxfat_dos_from_unix(int64_t t) {
    if (t < 315532800) t = 315532800;        /* 1980-01-01 */
    int64_t days = t / 86400, secs = t % 86400;
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    if (y > 2107) y = 2107;
    uint32_t date = ((uint32_t)(y - 1980) << 9) | (m << 5) | d;
    uint32_t time = ((uint32_t)(secs / 3600) << 11) | ((uint32_t)(secs / 60 % 60) << 5) |
                    (uint32_t)(secs % 60 / 2);
    return date << 16 | time;
}

int64_t hxfat_unix_from_dos(uint32_t dos) {
    unsigned date = dos >> 16, time = dos & 0xFFFF;
    unsigned y = 1980 + (date >> 9), m = (date >> 5) & 15, d = date & 31;
    if (m < 1) m = 1;
    if (m > 12) m = 12;
    if (d < 1) d = 1;
    return days_from_civil(y, m, d) * 86400 + (int64_t)(time >> 11) * 3600 +
           (int64_t)((time >> 5) & 63) * 60 + (int64_t)(time & 31) * 2;
}

uint32_t hxfat_now(HxFat *fs) {
    return hxfat_dos_from_unix(fs->clock ? fs->clock(fs->clock_ctx) : 1735689600);
}

void hxfat_set_clock(HxFat *fs, HxFatClock clock, void *ctx) {
    if (!fs) return;
    fs->clock = clock;
    fs->clock_ctx = ctx;
}

/* ============================================================
 *  Names
 * ============================================================ */

/* UTF-8 → UTF-16. Units written, or -errno. */
static int utf8_to_16(const char *s, size_t n, uint16_t *out, int max) {
    int len = 0;
    size_t i = 0;
    while (i < n) {
        uint32_t c = (uint8_t)s[i], need;
        if (c < 0x80)              { need = 0; }
        else if ((c & 0xE0) == 0xC0) { c &= 0x1F; need = 1; }
        else if ((c & 0xF0) == 0xE0) { c &= 0x0F; need = 2; }
        else if ((c & 0xF8) == 0xF0) { c &= 0x07; need = 3; }
        else return -HXFAT_EINVAL;
        if (i + need >= n + (need ? 0 : 1) && need) return -HXFAT_EINVAL;
        for (uint32_t k = 1; k <= need; k++) {
            uint8_t b = (uint8_t)s[i + k];
            if ((b & 0xC0) != 0x80) return -HXFAT_EINVAL;
            c = (c << 6) | (b & 0x3F);
        }
        if ((need == 1 && c < 0x80) || (need == 2 && c < 0x800) || (need == 3 && c < 0x10000) ||
            c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
            return -HXFAT_EINVAL;
        i += need + 1;
        if (c >= 0x10000) {
            if (len + 2 > max) return -HXFAT_ENAMETOOLONG;
            c -= 0x10000;
            out[len++] = (uint16_t)(0xD800 | (c >> 10));
            out[len++] = (uint16_t)(0xDC00 | (c & 0x3FF));
        } else {
            if (len + 1 > max) return -HXFAT_ENAMETOOLONG;
            out[len++] = (uint16_t)c;
        }
    }
    return len;
}

/* UTF-16 → UTF-8, NUL-terminated; a lone surrogate becomes U+FFFD. */
static void utf16_to_8(const uint16_t *s, int n, char *out, size_t max) {
    size_t o = 0;
    for (int i = 0; i < n; i++) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
            i++;
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            c = 0xFFFD;
        }
        uint8_t b[4];
        int k;
        if (c < 0x80)         { b[0] = (uint8_t)c; k = 1; }
        else if (c < 0x800)   { b[0] = (uint8_t)(0xC0 | (c >> 6)); b[1] = (uint8_t)(0x80 | (c & 0x3F)); k = 2; }
        else if (c < 0x10000) { b[0] = (uint8_t)(0xE0 | (c >> 12)); b[1] = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
                                b[2] = (uint8_t)(0x80 | (c & 0x3F)); k = 3; }
        else                  { b[0] = (uint8_t)(0xF0 | (c >> 18)); b[1] = (uint8_t)(0x80 | ((c >> 12) & 0x3F));
                                b[2] = (uint8_t)(0x80 | ((c >> 6) & 0x3F)); b[3] = (uint8_t)(0x80 | (c & 0x3F)); k = 4; }
        if (o + (size_t)k >= max) break;
        memcpy(out + o, b, (size_t)k);
        o += (size_t)k;
    }
    out[o] = 0;
}

static uint16_t name_fold(HxFat *fs, uint16_t c) {
#if HXFAT_EXFAT
    if (fs->type == HXFAT_TYPE_EXFAT) return hxfat_ex_upcase(fs, c);
#endif
    (void)fs;
    return (c >= 'a' && c <= 'z') ? (uint16_t)(c - 32) : c;
}

static int names_eq(HxFat *fs, const uint16_t *a, const uint16_t *b, int n) {
    for (int i = 0; i < n; i++)
        if (a[i] != b[i] && name_fold(fs, a[i]) != name_fold(fs, b[i])) return 0;
    return 1;
}

/* A path component → fs->want, checked for a new entry's name:
 * no control characters or "*:<>?\|, trailing dots and spaces
 * dropped (as Windows does). Units, or -errno. */
static int name_prepare(HxFat *fs, const char *s, int n) {
    int len = utf8_to_16(s, (size_t)n, fs->want, 255);
    if (len < 0) return len;
    while (len > 0 && (fs->want[len - 1] == '.' || fs->want[len - 1] == ' ')) len--;
    if (len == 0) return -HXFAT_EINVAL;
    for (int i = 0; i < len; i++) {
        uint16_t c = fs->want[i];
        if (c < 0x20 || c == '"' || c == '*' || c == '/' || c == ':' || c == '<' || c == '>' ||
            c == '?' || c == '\\' || c == '|' || c == 0x7F)
            return -HXFAT_EINVAL;
    }
    return len;
}

/* ============================================================
 *  Format dispatch
 * ============================================================ */

static int dir_next(HxFat *fs, const HxFatChain *dir, uint32_t *idx, HxFatFound *f) {
#if HXFAT_EXFAT
    if (fs->type == HXFAT_TYPE_EXFAT) return hxfat_exdir_next(fs, dir, idx, f);
#endif
#if HXFAT_ANY_FAT
    return hxfat_fatdir_next(fs, dir, idx, f);
#else
    (void)fs; (void)dir; (void)idx; (void)f;
    return -HXFAT_ENOTSUP;
#endif
}

static int dir_add(HxFat *fs, HxFatNode *dir, const uint16_t *name, int len, HxFatNode *n) {
#if HXFAT_EXFAT
    if (fs->type == HXFAT_TYPE_EXFAT) return hxfat_exdir_add(fs, dir, name, len, n);
#endif
#if HXFAT_ANY_FAT
    return hxfat_fatdir_add(fs, dir, name, len, n);
#else
    (void)fs; (void)dir; (void)name; (void)len; (void)n;
    return -HXFAT_ENOTSUP;
#endif
}

static int node_update(HxFat *fs, const HxFatNode *n) {
    if (!n->loc.count) return 0;
#if HXFAT_EXFAT
    if (fs->type == HXFAT_TYPE_EXFAT) return hxfat_exdir_update(fs, n);
#endif
#if HXFAT_ANY_FAT
    return hxfat_fatdir_update(fs, n);
#else
    return -HXFAT_ENOTSUP;
#endif
}

static int entry_remove(HxFat *fs, const HxFatLoc *loc) {
#if HXFAT_EXFAT
    if (fs->type == HXFAT_TYPE_EXFAT) return hxfat_exdir_remove(fs, loc);
#endif
#if HXFAT_ANY_FAT
    return hxfat_fatdir_remove(fs, loc);
#else
    (void)fs; (void)loc;
    return -HXFAT_ENOTSUP;
#endif
}

/* Clusters a chain holds: from its size, or by walking (FAT dirs). */
static int chain_count(HxFat *fs, const HxFatChain *ch, uint32_t *count, uint32_t *last) {
    *count = 0;
    *last  = 0;
    if (!ch->clus) return 0;
    if (ch->contig) {
        *count = hxfat_nclus(fs, ch->size);
        *last  = ch->clus + *count - 1;
        return 0;
    }
    uint32_t c = ch->clus, n = 1;
    for (;;) {
        uint32_t nx;
        int rc = chain_next(fs, ch, c, n - 1, &nx);
        if (rc) return rc;
        if (nx == HXFAT_EOC) break;
        c = nx;
        if (++n > fs->clusters) return -HXFAT_EIO;
    }
    *count = n;
    *last  = c;
    return 0;
}

int hxfat_dir_grow(HxFat *fs, HxFatNode *dir) {
    if (hxfat_fixed_root(fs, &dir->data)) return -HXFAT_ENOSPC;
    uint32_t have, last;
    int rc = chain_count(fs, &dir->data, &have, &last);
    if (rc) return rc;
    if (fs->type != HXFAT_TYPE_EXFAT && ((uint64_t)(have + 1) << hxfat_cb_shift(fs)) > (65536u * 32u))
        return -HXFAT_ENOSPC;   /* FAT directories stop at 65536 entries */
    uint32_t old_first = dir->data.clus;
    rc = hxfat_chain_extend(fs, &dir->data, last, have, 1);
    if (rc) return rc;
    uint32_t c;
    rc = chain_walk(fs, &dir->data, dir->data.clus, 0, have, &c);
    if (rc) return rc < 0 ? rc : -HXFAT_EIO;
    rc = hxfat_zero_cluster(fs, c);
    if (rc) return rc;
    if (fs->type == HXFAT_TYPE_EXFAT && dir->loc.count) {
        dir->data.size = (uint64_t)(have + 1) << hxfat_cb_shift(fs);
        dir->valid = dir->data.size;
        rc = node_update(fs, dir);
        if (rc) return rc;
    }
    (void)old_first;
    return 0;
}

int hxfat_dir_find_free(HxFat *fs, HxFatNode *dir, uint32_t cnt, uint32_t *slot) {
    uint32_t run = 0, start = 0;
    int ex = fs->type == HXFAT_TYPE_EXFAT;
    for (uint32_t idx = 0;;) {
        uint8_t *e;
        int rc = hxfat_dir_entry(fs, &dir->data, idx, HXFAT_CG_READ, &e);
        if (rc < 0) return rc;
        if (rc == 1) {
            rc = hxfat_dir_grow(fs, dir);
            if (rc) return rc;
            continue;   /* read idx again, now inside the new cluster */
        }
        int is_free = ex ? !(e[0] & 0x80) : (e[0] == 0x00 || e[0] == 0xE5);
        if (is_free) {
            if (!run) start = idx;
            if (++run == cnt) { *slot = start; return 0; }
        } else {
            run = 0;
        }
        idx++;
    }
}

/* ============================================================
 *  Paths
 * ============================================================ */

static void root_node(HxFat *fs, HxFatNode *n) {
    memset(n, 0, sizeof *n);
    n->attr = HXFAT_ATTR_DIR;
    n->data.clus = fs->root_clus;
}

static int same_loc(const HxFatLoc *a, const HxFatLoc *b) {
    return a->count && b->count && a->dir.clus == b->dir.clus && a->main == b->main;
}

/* Copy `path` into fs->path as "a/b/c": no empty or "." parts, ".."
 * applied (stopping at the root). Its length, or -errno. */
static int path_normalize(HxFat *fs, const char *path) {
    size_t o = 0;
    const char *s = path;
    while (*s) {
        while (*s == '/') s++;
        if (!*s) break;
        const char *e = s;
        while (*e && *e != '/') e++;
        size_t n = (size_t)(e - s);
        if (n == 1 && s[0] == '.') {
            /* skip */
        } else if (n == 2 && s[0] == '.' && s[1] == '.') {
            while (o > 0 && fs->path[o - 1] != '/') o--;
            if (o > 0) o--;
        } else {
            if (o + (o ? 1 : 0) + n + 1 > sizeof fs->path) return -HXFAT_ENAMETOOLONG;
            if (o) fs->path[o++] = '/';
            memcpy(fs->path + o, s, n);
            o += n;
        }
        s = e;
    }
    fs->path[o] = 0;
    return (int)o;
}

static int dir_lookup(HxFat *fs, const HxFatNode *dir, int wlen, HxFatNode *out) {
    uint32_t idx = 0;
    HxFatFound f;
#if HXFAT_EXFAT
    /* exFAT keeps a hash of each up-cased name: most entries are
     * ruled out without comparing (or folding) a character. */
    int ex = fs->type == HXFAT_TYPE_EXFAT;
    uint16_t hash = ex ? hxfat_ex_name_hash(fs, fs->want, wlen) : 0;
#endif
    for (;;) {
        int rc = dir_next(fs, &dir->data, &idx, &f);
        if (rc <= 0) return rc ? rc : -HXFAT_ENOENT;
#if HXFAT_EXFAT
        if (ex && f.hash != hash) continue;
#endif
        if (f.nlen == wlen && names_eq(fs, fs->name, fs->want, wlen)) {
            fs->name_len = f.nlen;
            *out = f.node;
            return 0;
        }
#if HXFAT_ANY_FAT
        if (f.has_sfn) {
            uint16_t s[13];
            int n = hxfat_sfn_text(f.sfn, 0, s);
            if (n == wlen && names_eq(fs, s, fs->want, wlen)) {
                fs->name_len = f.nlen;
                *out = f.node;
                return 0;
            }
        }
#endif
    }
}

/* Resolve a path. 0: *node is the last component and *parent the
 * directory holding it. -ENOENT with *leaf set: only the last
 * component is missing (*parent holds where it would go). With
 * `forbid`, walking through that entry fails with -EINVAL (a
 * directory moved into itself). */
static int resolve(HxFat *fs, const char *path, HxFatNode *parent, HxFatNode *node,
                   const char **leaf, int *leaf_len, const HxFatLoc *forbid) {
    if (leaf) *leaf = NULL;
    int plen = path_normalize(fs, path);
    if (plen < 0) return plen;
    root_node(fs, node);
    *parent = *node;
    fs->name_len = 0;
    const char *s = fs->path;
    while (*s) {
        const char *e = s;
        while (*e && *e != '/') e++;
        int n = (int)(e - s);
        if (!(node->attr & HXFAT_ATTR_DIR)) return -HXFAT_ENOTDIR;
        *parent = *node;
        int wlen = utf8_to_16(s, (size_t)n, fs->want, 255);
        if (wlen < 0) return wlen;
        int rc = dir_lookup(fs, parent, wlen, node);
        if (rc == -HXFAT_ENOENT && !*e) {
            if (leaf) { *leaf = s; *leaf_len = n; }
            return rc;
        }
        if (rc) return rc;
        if (forbid && same_loc(&node->loc, forbid) && *e) return -HXFAT_EINVAL;
        s = *e ? e + 1 : e;
    }
    return 0;
}

static int file_busy(HxFat *fs, const HxFatLoc *loc, int writing) {
    for (HxFatFile *o = fs->open; o; o = o->next)
        if (same_loc(&o->node.loc, loc) && (writing || (o->flags & HXFAT_O_ACCMODE) != HXFAT_O_RDONLY))
            return 1;
    return 0;
}

static int dir_is_empty(HxFat *fs, const HxFatNode *dir) {
    uint32_t idx = 0;
    HxFatFound f;
    int rc = dir_next(fs, &dir->data, &idx, &f);
    return rc < 0 ? rc : rc == 0;
}

/* Make a new entry (and, for a directory, its first cluster). */
static int node_create(HxFat *fs, HxFatNode *parent, const char *leaf, int leaf_len, uint8_t attr,
                       HxFatNode *out) {
    int wlen = name_prepare(fs, leaf, leaf_len);
    if (wlen < 0) return wlen;
    int rc = hxfat_begin_write(fs);
    if (rc) return rc;
    memset(out, 0, sizeof *out);
    out->attr  = attr;
    out->mtime = hxfat_now(fs);
    if (attr & HXFAT_ATTR_DIR) {
        rc = hxfat_chain_extend(fs, &out->data, 0, 0, 1);
        if (rc) return rc;
        rc = hxfat_zero_cluster(fs, out->data.clus);
#if HXFAT_ANY_FAT
        if (!rc && fs->type != HXFAT_TYPE_EXFAT)
            rc = hxfat_fatdir_dots(fs, out->data.clus, parent->loc.count ? parent->data.clus : 0, out->mtime);
#endif
        if (fs->type == HXFAT_TYPE_EXFAT) {
            out->data.size = fs->cbytes;
            out->valid     = fs->cbytes;
        } else {
            out->data.size = 0;
        }
        if (rc) goto undo;
    }
    rc = dir_add(fs, parent, fs->want, wlen, out);
    if (rc) goto undo;
    return 0;
undo:
    if (out->data.clus) hxfat_chain_trunc(fs, &out->data, 0, 1);
    return rc;
}

/* Remove an entry, make that durable, then free its clusters. */
static int node_remove(HxFat *fs, HxFatNode *n) {
    int rc = hxfat_begin_write(fs);
    if (!rc) rc = entry_remove(fs, &n->loc);
    if (!rc) rc = hxfat_cache_flush(fs);
    if (!rc && n->data.clus) {
        uint32_t total = hxfat_nclus(fs, n->data.size);
        rc = hxfat_chain_trunc(fs, &n->data, 0, total);
    }
    return rc;
}

/* ============================================================
 *  Mount
 * ============================================================ */

static int is_fat_part_type(uint8_t t) {
    return t == 0x01 || t == 0x04 || t == 0x06 || t == 0x0B || t == 0x0C || t == 0x0E || t == 0x07;
}

/* 1 exFAT, 2 FAT, 0 neither. */
static int probe(const uint8_t *bs, uint32_t ss) {
    if (hxfat_ex_probe(bs)) return 1;
#if HXFAT_ANY_FAT
    if (hxfat_fat_probe(bs, ss)) return 2;
#else
    /* No FAT code: still recognise a FAT boot sector, to say ENOTSUP. */
    if (bs[510] == 0x55 && bs[511] == 0xAA && (bs[0] == 0xEB || bs[0] == 0xE9) &&
        hxfat_rd16(bs + 11) == ss && bs[13] && !(bs[13] & (bs[13] - 1)))
        return 2;
#endif
    return 0;
}

static int read_sector(HxFat *fs, uint64_t lba, const uint8_t **out) {
    int err = 0;
    const uint8_t *p = hxfat_cget(fs, lba, HXFAT_CK_DATA, HXFAT_CG_READ, &err);
    if (!p) return err;
    *out = p;
    return 0;
}

static const uint8_t k_gpt_basic_data[16] = {
    0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44, 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7,
};

/* The first sector of the first FAT-family volume. */
static int find_volume(HxFat *fs, uint64_t *part, int *kind) {
    const uint8_t *p;
    int rc = read_sector(fs, 0, &p);
    if (rc) return rc;
    if ((*kind = probe(p, fs->ss)) != 0) { *part = 0; return 0; }
    if (p[510] != 0x55 || p[511] != 0xAA) return -HXFAT_ENODEV;

    uint64_t cand[4];
    int ncand = 0, gpt = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = p + 446 + 16 * i;
        if (e[4] == 0xEE) gpt = 1;
        else if (is_fat_part_type(e[4]) && hxfat_rd32(e + 8)) cand[ncand++] = hxfat_rd32(e + 8);
    }
    if (gpt) {
        rc = read_sector(fs, 1, &p);
        if (rc) return rc;
        if (memcmp(p, "EFI PART", 8) != 0) return -HXFAT_ENODEV;
        uint64_t elba = hxfat_rd64(p + 72);
        uint32_t nent = hxfat_rd32(p + 80), esz = hxfat_rd32(p + 84);
        if (esz < 128 || esz > fs->ss || (esz & (esz - 1))) return -HXFAT_ENODEV;
        if (nent > 256) nent = 256;
        uint32_t per = fs->ss / esz;
        for (uint32_t i = 0; i < nent; i++) {
            rc = read_sector(fs, elba + i / per, &p);
            if (rc) return rc;
            const uint8_t *e = p + (i % per) * esz;
            if (memcmp(e, k_gpt_basic_data, 16) != 0) continue;
            uint64_t first = hxfat_rd64(e + 32);
            rc = read_sector(fs, first, &p);
            if (rc) return rc;
            if ((*kind = probe(p, fs->ss)) != 0) { *part = first; return 0; }
            rc = read_sector(fs, elba + i / per, &p);
            if (rc) return rc;
        }
        return -HXFAT_ENODEV;
    }
    for (int i = 0; i < ncand; i++) {
        rc = read_sector(fs, cand[i], &p);
        if (rc) return rc;
        if ((*kind = probe(p, fs->ss)) != 0) { *part = cand[i]; return 0; }
    }
    return -HXFAT_ENODEV;
}

int hxfat_mount(HxFat *fs, const BlockDev *dev, unsigned flags) {
    if (!fs || !dev || !dev->read || !dev->write) return -HXFAT_EINVAL;
    uint32_t ss = dev->sector_size;
    if (ss < 512 || (ss & (ss - 1))) return -HXFAT_EINVAL;
    if (ss > HXFAT_MAX_SECTOR_SIZE) return -HXFAT_EINVAL;
    memset(fs, 0, sizeof *fs);
    fs->dev        = dev;
    fs->ss         = ss;
    fs->ss_shift   = (uint8_t)hxfat_log2(ss);
    fs->rdonly     = (flags & HXFAT_MOUNT_RDONLY) != 0;
    fs->free_count = HXFAT_UNKNOWN;
    fs->next_free  = 2;

    uint64_t part;
    int kind, rc = find_volume(fs, &part, &kind);
    if (rc) goto fail;
    const uint8_t *bs;
    rc = read_sector(fs, part, &bs);
    if (rc) goto fail;
    fs->part_lba = part;
    if (kind == 1) {
#if HXFAT_EXFAT
        rc = hxfat_ex_mount(fs, bs, part);
#else
        rc = -HXFAT_ENOTSUP;
#endif
    } else {
#if HXFAT_ANY_FAT
        rc = hxfat_fat_mount(fs, bs, part);
#else
        rc = -HXFAT_ENOTSUP;
#endif
    }
    if (rc) goto fail;
    if (fs->heap_lba + ((uint64_t)fs->clusters << fs->cs_shift) > dev->sector_count) {
        rc = -HXFAT_EINVAL;    /* the volume runs past the end of the device */
        goto fail;
    }
    return 0;
fail:
    fs->dev = NULL;
    return rc;
}

int hxfat_type(const HxFat *fs) { return fs && fs->dev ? fs->type : HXFAT_TYPE_NONE; }

static int file_flush_entry(HxFatFile *f);

int hxfat_sync(HxFat *fs) {
    if (!fs || !fs->dev) return -HXFAT_EINVAL;
    int rc = 0;
    for (HxFatFile *o = fs->open; o; o = o->next) {
        int r = file_flush_entry(o);
        if (r && !rc) rc = r;
    }
#if HXFAT_ANY_FAT
    if (fs->fsinfo_dirty && fs->type == HXFAT_TYPE_FAT32 && !fs->rdonly) {
        int r = hxfat_fat_put_fsinfo(fs);
        if (r && !rc) rc = r;
    }
#endif
    int r = hxfat_cache_flush(fs);
    return rc ? rc : r;
}

int hxfat_unmount(HxFat *fs) {
    if (!fs || !fs->dev) return -HXFAT_EINVAL;
    int rc = 0;
    while (fs->open) {
        int r = hxfat_close(fs->open);
        if (r && !rc) rc = r;
    }
    int r = hxfat_sync(fs);
    if (r && !rc) rc = r;
    if (!rc && fs->dirty_set && !fs->was_dirty) {
#if HXFAT_EXFAT
        if (fs->type == HXFAT_TYPE_EXFAT) rc = hxfat_ex_set_dirty(fs, 0);
#endif
#if HXFAT_ANY_FAT
        if (fs->type != HXFAT_TYPE_EXFAT) rc = hxfat_fat_set_dirty(fs, 0);
#endif
        if (!rc) rc = hxfat_cache_flush(fs);
    }
    fs->dev = NULL;
    return rc;
}

int hxfat_statfs(HxFat *fs, HxFatStatfs *out) {
    if (!fs || !fs->dev || !out) return -HXFAT_EINVAL;
    if (fs->free_count == HXFAT_UNKNOWN) {
        uint32_t n = 0;
#if HXFAT_EXFAT
        if (fs->type == HXFAT_TYPE_EXFAT) {
            int rc = hxfat_ex_count_free(fs, &n);
            if (rc) return rc;
        } else
#endif
        {
            for (uint32_t c = 2; c <= fs->clusters + 1; c++) {
                uint32_t v;
                int rc = hxfat_fat_raw(fs, c, &v, 0, 0);
                if (rc) return rc;
                n += v == 0;
            }
        }
        fs->free_count = n;
        fs->fsinfo_dirty = 1;
    }
    out->type          = fs->type;
    out->cluster_bytes = fs->cbytes;
    out->clusters      = fs->clusters;
    out->free_clusters = fs->free_count;
    return 0;
}

/* ============================================================
 *  Files
 * ============================================================ */

static int file_writable(const HxFatFile *f) {
    return (f->flags & HXFAT_O_ACCMODE) != HXFAT_O_RDONLY;
}

/* The cluster holding cluster-index idx of the file. */
static int file_clus(HxFatFile *f, uint32_t idx, uint32_t *c) {
    HxFat *fs = f->fs;
    if (!f->node.data.clus) return -HXFAT_EIO;
    if (!f->cur_clus || idx < f->cur_idx) {
        f->cur_clus = f->node.data.clus;
        f->cur_idx  = 0;
    }
    int rc = chain_walk(fs, &f->node.data, f->cur_clus, f->cur_idx, idx, c);
    if (rc) return rc < 0 ? rc : -HXFAT_EIO;
    f->cur_clus = *c;
    f->cur_idx  = idx;
    return 0;
}

static int file_flush_entry(HxFatFile *f) {
    if (!f->dirty) return 0;
    f->node.mtime = hxfat_now(f->fs);
    f->node.attr |= HXFAT_ATTR_ARCHIVE;
    int rc = node_update(f->fs, &f->node);
    if (!rc) f->dirty = 0;
    return rc;
}

int hxfat_open(HxFat *fs, HxFatFile *f, const char *path, int flags) {
    if (!fs || !fs->dev || !f || !path) return -HXFAT_EINVAL;
    int acc = flags & HXFAT_O_ACCMODE;
    if (acc == HXFAT_O_ACCMODE) return -HXFAT_EINVAL;
    int writing = acc != HXFAT_O_RDONLY;
    if ((writing || (flags & (HXFAT_O_CREAT | HXFAT_O_TRUNC))) && fs->rdonly) return -HXFAT_EROFS;

    HxFatNode parent, node;
    const char *leaf;
    int leaf_len, rc = resolve(fs, path, &parent, &node, &leaf, &leaf_len, NULL);
    if (rc == -HXFAT_ENOENT && leaf && (flags & HXFAT_O_CREAT)) {
        rc = node_create(fs, &parent, leaf, leaf_len, HXFAT_ATTR_ARCHIVE, &node);
        if (rc) return rc;
    } else if (rc) {
        return rc;
    } else if ((flags & HXFAT_O_CREAT) && (flags & HXFAT_O_EXCL)) {
        return -HXFAT_EEXIST;
    }
    if (node.attr & HXFAT_ATTR_DIR) return -HXFAT_EISDIR;
    if (writing && (node.attr & HXFAT_ATTR_RDONLY)) return -HXFAT_EACCES;
    if (file_busy(fs, &node.loc, writing)) return -HXFAT_EBUSY;

    memset(f, 0, sizeof *f);
    f->fs    = fs;
    f->node  = node;
    f->flags = (uint16_t)flags;
    if (writing && (flags & HXFAT_O_TRUNC) && node.data.size) {
        rc = hxfat_truncate(f, 0);
        if (rc) { f->fs = NULL; return rc; }
    }
    f->next  = fs->open;
    fs->open = f;
    return 0;
}

int hxfat_fsync(HxFatFile *f) {
    if (!f || !f->fs) return -HXFAT_EBADF;
    int rc = file_flush_entry(f);
    int r = hxfat_cache_flush(f->fs);
    return rc ? rc : r;
}

int hxfat_close(HxFatFile *f) {
    if (!f || !f->fs) return -HXFAT_EBADF;
    HxFat *fs = f->fs;
    int rc = 0;
    if (f->dirty) rc = hxfat_fsync(f);
    for (HxFatFile **pp = &fs->open; *pp; pp = &(*pp)->next)
        if (*pp == f) { *pp = f->next; break; }
    f->fs = NULL;
    return rc;
}

int32_t hxfat_read(HxFatFile *f, void *buf, size_t len) {
    if (!f || !f->fs) return -HXFAT_EBADF;
    if ((f->flags & HXFAT_O_ACCMODE) == HXFAT_O_WRONLY) return -HXFAT_EBADF;
    if (!buf && len) return -HXFAT_EINVAL;
    HxFat *fs = f->fs;
    HxFatNode *n = &f->node;
    if (len > INT32_MAX) len = INT32_MAX;
    if (f->pos >= n->data.size) return 0;
    if (len > n->data.size - f->pos) len = (size_t)(n->data.size - f->pos);
    uint8_t *dst = (uint8_t *)buf;
    size_t done = 0;
    uint32_t cmask = fs->cbytes - 1, smask = fs->ss - 1;
    while (done < len) {
        uint64_t pos = f->pos + done;
        size_t left = len - done, step;
        uint32_t coff = (uint32_t)(pos & cmask);
        if (pos >= n->valid) {   /* exFAT: past the valid data reads as zeros */
            step = left;
            memset(dst + done, 0, step);
            done += step;
            break;
        }
        if (left > n->valid - pos) left = (size_t)(n->valid - pos);
        uint32_t c;
        int rc = file_clus(f, (uint32_t)(pos >> hxfat_cb_shift(fs)), &c);
        if (rc) return done ? (int32_t)done : rc;
        uint32_t sec = coff >> fs->ss_shift, soff = coff & smask;
        uint64_t lba = hxfat_clus_lba(fs, c) + sec;
        if (soff == 0 && left >= fs->ss) {
            uint32_t nsec = (uint32_t)(left >> fs->ss_shift);
            uint32_t room = (1u << fs->cs_shift) - sec;
            if (nsec > room) nsec = room;
            rc = cache_before_direct(fs, lba, nsec, 0);
            if (!rc) rc = fs->dev->read(fs->dev->ctx, lba, dst + done, nsec);
            if (rc) return done ? (int32_t)done : dev_err(rc);
            step = (size_t)nsec << fs->ss_shift;
        } else {
            int err = 0;
            const uint8_t *p = hxfat_cget(fs, lba, HXFAT_CK_DATA, HXFAT_CG_READ, &err);
            if (!p) return done ? (int32_t)done : err;
            step = fs->ss - soff;
            if (step > left) step = left;
            memcpy(dst + done, p + soff, step);
        }
        done += step;
    }
    f->pos += done;
    return (int32_t)done;
}

/* Allocate clusters so the file can hold `end` bytes; size grows to
 * `end`. */
static int file_reserve(HxFatFile *f, uint64_t end) {
    HxFat *fs = f->fs;
    HxFatNode *n = &f->node;
    if (end <= n->data.size) return 0;
    uint32_t have = n->data.clus ? hxfat_nclus(fs, n->data.size) : 0;
    uint32_t need = hxfat_nclus(fs, end);
    if (need > have) {
        uint32_t last = 0;
        if (have) {
            int rc = file_clus(f, have - 1, &last);
            if (rc) return rc;
        }
        int rc = hxfat_chain_extend(fs, &n->data, last, have, need - have);
        if (rc) return rc;
    }
    n->data.size = end;
    f->dirty = 1;
    return 0;
}

/* Write len bytes at pos (src NULL: zeros). Bytes written or -errno. */
static int64_t file_write_at(HxFatFile *f, uint64_t pos, const uint8_t *src, uint64_t len) {
    HxFat *fs = f->fs;
    HxFatNode *n = &f->node;
    int ex = fs->type == HXFAT_TYPE_EXFAT;
    if (pos > n->valid) {
        int64_t z = file_write_at(f, n->valid, NULL, pos - n->valid);
        if (z < 0) return z;
    }
    if (!len) return 0;
    uint64_t old_size = n->data.size;
    int rc = file_reserve(f, pos + len);
    if (rc) return rc;
    uint32_t cmask = fs->cbytes - 1, smask = fs->ss - 1;
    uint64_t done = 0;
    while (done < len) {
        uint64_t p = pos + done, left = len - done, step;
        uint32_t c;
        rc = file_clus(f, (uint32_t)(p >> hxfat_cb_shift(fs)), &c);
        if (rc) break;
        uint32_t coff = (uint32_t)(p & cmask), sec = coff >> fs->ss_shift, soff = coff & smask;
        uint64_t lba = hxfat_clus_lba(fs, c) + sec;
        if (src && soff == 0 && left >= fs->ss) {
            uint32_t nsec = (uint32_t)(left >> fs->ss_shift > 0xFFFF ? 0xFFFF : left >> fs->ss_shift);
            uint32_t room = (1u << fs->cs_shift) - sec;
            if (nsec > room) nsec = room;
            rc = cache_before_direct(fs, lba, nsec, 1);
            if (!rc) rc = fs->dev->write(fs->dev->ctx, lba, src + done, nsec);
            if (rc) { rc = dev_err(rc); break; }
            step = (uint64_t)nsec << fs->ss_shift;
        } else {
            /* A sector wholly past the valid data needn't be read. */
            int mode = (p - soff >= n->valid) ? HXFAT_CG_NEW : HXFAT_CG_WRITE;
            int err = 0;
            uint8_t *b = hxfat_cget(fs, lba, HXFAT_CK_DATA, mode, &err);
            if (!b) { rc = err; break; }
            step = fs->ss - soff;
            if (step > left) step = left;
            if (src) memcpy(b + soff, src + done, (size_t)step);
            else     memset(b + soff, 0, (size_t)step);
        }
        done += step;
        if (p + step > n->valid) n->valid = p + step;
    }
    if (done < len) {
        /* Give back what the failed part reserved. */
        uint64_t keep = pos + done > old_size ? pos + done : old_size;
        uint32_t total = hxfat_nclus(fs, n->data.size);
        hxfat_chain_trunc(fs, &n->data, hxfat_nclus(fs, keep), total);
        n->data.size = keep;
        if (n->valid > keep) n->valid = keep;
        f->cur_clus = 0;
        if (!done) return rc;
    }
    if (!ex) n->valid = n->data.size;
    f->dirty = 1;
    return (int64_t)done;
}

int32_t hxfat_write(HxFatFile *f, const void *buf, size_t len) {
    if (!f || !f->fs) return -HXFAT_EBADF;
    if (!file_writable(f)) return -HXFAT_EBADF;
    if (!buf && len) return -HXFAT_EINVAL;
    int rc = hxfat_begin_write(f->fs);
    if (rc) return rc;
    if (f->flags & HXFAT_O_APPEND) f->pos = f->node.data.size;
    if (len > INT32_MAX) len = INT32_MAX;
    if (!len) return 0;
    if (f->fs->type != HXFAT_TYPE_EXFAT) {
        if (f->pos >= 0xFFFFFFFFu) return -HXFAT_EFBIG;
        if (len > 0xFFFFFFFFu - f->pos) len = (size_t)(0xFFFFFFFFu - f->pos);
    }
    int64_t n = file_write_at(f, f->pos, (const uint8_t *)buf, len);
    if (n == -HXFAT_ENOSPC) {
        /* Write what fits: the rest of the last cluster plus the free ones. */
        HxFatStatfs st;
        HxFatNode *nd = &f->node;
        if (hxfat_statfs(f->fs, &st) == 0 && f->pos <= nd->valid) {
            uint64_t alloc = nd->data.clus ? (uint64_t)hxfat_nclus(f->fs, nd->data.size) << hxfat_cb_shift(f->fs) : 0;
            uint64_t room = alloc + ((uint64_t)st.free_clusters << hxfat_cb_shift(f->fs));
            if (room > f->pos && room - f->pos < len)
                n = file_write_at(f, f->pos, (const uint8_t *)buf, room - f->pos);
        }
    }
    if (n < 0) return (int32_t)n;
    f->pos += (uint64_t)n;
    return (int32_t)n;
}

int64_t hxfat_seek(HxFatFile *f, int64_t off, int whence) {
    if (!f || !f->fs) return -HXFAT_EBADF;
    int64_t base;
    switch (whence) {
    case HXFAT_SEEK_SET: base = 0; break;
    case HXFAT_SEEK_CUR: base = (int64_t)f->pos; break;
    case HXFAT_SEEK_END: base = (int64_t)f->node.data.size; break;
    default: return -HXFAT_EINVAL;
    }
    if ((off < 0 && base + off < 0) || (off > 0 && base > INT64_MAX - off)) return -HXFAT_EINVAL;
    f->pos = (uint64_t)(base + off);
    return (int64_t)f->pos;
}

int64_t  hxfat_tell(const HxFatFile *f) { return f && f->fs ? (int64_t)f->pos : -HXFAT_EBADF; }
uint64_t hxfat_size(const HxFatFile *f) { return f && f->fs ? f->node.data.size : 0; }

int hxfat_truncate(HxFatFile *f, uint64_t len) {
    if (!f || !f->fs) return -HXFAT_EBADF;
    if (!file_writable(f)) return -HXFAT_EBADF;
    HxFat *fs = f->fs;
    HxFatNode *n = &f->node;
    int rc = hxfat_begin_write(fs);
    if (rc) return rc;
    if (fs->type != HXFAT_TYPE_EXFAT && len > 0xFFFFFFFFu) return -HXFAT_EFBIG;
    if (len < n->data.size) {
        uint32_t keep = hxfat_nclus(fs, len), total = hxfat_nclus(fs, n->data.size);
        HxFatChain cut = n->data;
        n->data.size = len;
        if (n->valid > len) n->valid = len;
        f->cur_clus = 0;
        f->dirty = 1;
        if (keep < total) {
            /* The entry stops pointing at the tail before it is freed. */
            if (!keep) {
                n->data.clus   = 0;
                n->data.contig = 0;
            }
            rc = file_flush_entry(f);
            if (!rc) rc = hxfat_cache_flush(fs);
            if (!rc) rc = hxfat_chain_trunc(fs, &cut, keep, total);
            if (rc) return rc;
        }
    } else if (len > n->data.size) {
        if (fs->type == HXFAT_TYPE_EXFAT) {
            rc = file_reserve(f, len);     /* the tail stays past ValidDataLength */
        } else {
            int64_t w = file_write_at(f, n->data.size, NULL, len - n->data.size);
            rc = w < 0 ? (int)w : 0;
        }
        if (rc) return rc;
    }
    return 0;
}

/* ============================================================
 *  Names: stat, mkdir, unlink, rename, chmod
 * ============================================================ */

static void fill_stat(HxFat *fs, const HxFatNode *n, HxFatStat *out) {
    utf16_to_8(fs->name, fs->name_len, out->name, sizeof out->name);
    out->size  = (n->attr & HXFAT_ATTR_DIR) ? 0 : n->data.size;
    out->mtime = hxfat_unix_from_dos(n->mtime);
    out->attr  = n->attr;
}

int hxfat_stat(HxFat *fs, const char *path, HxFatStat *out) {
    if (!fs || !fs->dev || !path || !out) return -HXFAT_EINVAL;
    HxFatNode parent, node;
    int rc = resolve(fs, path, &parent, &node, NULL, NULL, NULL);
    if (rc) return rc;
    fill_stat(fs, &node, out);
    return 0;
}

int hxfat_mkdir(HxFat *fs, const char *path) {
    if (!fs || !fs->dev || !path) return -HXFAT_EINVAL;
    if (fs->rdonly) return -HXFAT_EROFS;
    HxFatNode parent, node;
    const char *leaf;
    int leaf_len, rc = resolve(fs, path, &parent, &node, &leaf, &leaf_len, NULL);
    if (rc == 0) return -HXFAT_EEXIST;
    if (rc != -HXFAT_ENOENT || !leaf) return rc;
    rc = node_create(fs, &parent, leaf, leaf_len, HXFAT_ATTR_DIR, &node);
    if (rc) return rc;
    return hxfat_cache_flush(fs);
}

int hxfat_unlink(HxFat *fs, const char *path) {
    if (!fs || !fs->dev || !path) return -HXFAT_EINVAL;
    if (fs->rdonly) return -HXFAT_EROFS;
    HxFatNode parent, node;
    int rc = resolve(fs, path, &parent, &node, NULL, NULL, NULL);
    if (rc) return rc;
    if (!node.loc.count) return -HXFAT_EBUSY;     /* the root */
    if (node.attr & HXFAT_ATTR_RDONLY) return -HXFAT_EACCES;
    if (node.attr & HXFAT_ATTR_DIR) {
        rc = dir_is_empty(fs, &node);
        if (rc < 0) return rc;
        if (!rc) return -HXFAT_ENOTEMPTY;
    }
    if (file_busy(fs, &node.loc, 1)) return -HXFAT_EBUSY;
    rc = node_remove(fs, &node);
    if (rc) return rc;
    return hxfat_cache_flush(fs);
}

static const char *path_leaf(const char *p, int *len) {
    const char *s = p;
    while (strchr(s, '/')) s = strchr(s, '/') + 1;
    *len = (int)strlen(s);
    return s;
}

int hxfat_rename(HxFat *fs, const char *from, const char *to) {
    if (!fs || !fs->dev || !from || !to) return -HXFAT_EINVAL;
    if (fs->rdonly) return -HXFAT_EROFS;
    HxFatNode sparent, src, dparent, dst;
    int rc = resolve(fs, from, &sparent, &src, NULL, NULL, NULL);
    if (rc) return rc;
    if (!src.loc.count) return -HXFAT_EBUSY;
    if (file_busy(fs, &src.loc, 1)) return -HXFAT_EBUSY;

    const char *leaf;
    int leaf_len, replace = 0;
    rc = resolve(fs, to, &dparent, &dst, &leaf, &leaf_len, &src.loc);
    if (rc == 0) {
        if (!dst.loc.count) return -HXFAT_EBUSY;          /* onto the root */
        if (!same_loc(&dst.loc, &src.loc)) {             /* else a change of case */
            if (dst.attr & HXFAT_ATTR_DIR) {
                if (!(src.attr & HXFAT_ATTR_DIR)) return -HXFAT_EISDIR;
                rc = dir_is_empty(fs, &dst);
                if (rc < 0) return rc;
                if (!rc) return -HXFAT_ENOTEMPTY;
            } else if (src.attr & HXFAT_ATTR_DIR) {
                return -HXFAT_ENOTDIR;
            }
            if (file_busy(fs, &dst.loc, 1)) return -HXFAT_EBUSY;
            if (dst.attr & HXFAT_ATTR_RDONLY) return -HXFAT_EACCES;
            replace = 1;
        }
        leaf = path_leaf(fs->path, &leaf_len);
    } else if (rc != -HXFAT_ENOENT || !leaf) {
        return rc;
    }
    if (same_loc(&dparent.loc, &src.loc)) return -HXFAT_EINVAL;   /* into itself */

    int wlen = name_prepare(fs, leaf, leaf_len);
    if (wlen < 0) return wlen;
    rc = hxfat_begin_write(fs);
    if (rc) return rc;

    /* Replace an existing target: unlink it, then free it. Entries
     * never move, so dparent stays good. */
    if (replace) {
        rc = node_remove(fs, &dst);
        if (rc) return rc;
    }
    /* Unlink first, then link under the new name: a cut in between
     * leaks the clusters but never cross-links them. */
    rc = entry_remove(fs, &src.loc);
    if (!rc) rc = hxfat_cache_flush(fs);
    if (rc) return rc;
    HxFatNode moved = src;
    rc = dir_add(fs, &dparent, fs->want, wlen, &moved);
    if (rc) {
        /* Put it back where it was: its slots are free again. */
        HxFatNode back = src;
        int r2 = resolve(fs, from, &sparent, &dst, &leaf, &leaf_len, NULL);
        if (r2 == -HXFAT_ENOENT && leaf) {
            int bl = name_prepare(fs, leaf, leaf_len);
            if (bl > 0) r2 = dir_add(fs, &sparent, fs->want, bl, &back);
        }
        (void)r2;
        hxfat_cache_flush(fs);
        return rc;
    }
#if HXFAT_ANY_FAT
    if ((src.attr & HXFAT_ATTR_DIR) && fs->type != HXFAT_TYPE_EXFAT &&
        !(dparent.loc.count == sparent.loc.count && dparent.data.clus == sparent.data.clus)) {
        rc = hxfat_fatdir_set_parent(fs, src.data.clus, dparent.loc.count ? dparent.data.clus : 0);
        if (rc) return rc;
    }
#endif
    return hxfat_cache_flush(fs);
}

int hxfat_chmod(HxFat *fs, const char *path, uint8_t attr) {
    if (!fs || !fs->dev || !path) return -HXFAT_EINVAL;
    if (fs->rdonly) return -HXFAT_EROFS;
    HxFatNode parent, node;
    int rc = resolve(fs, path, &parent, &node, NULL, NULL, NULL);
    if (rc) return rc;
    if (!node.loc.count) return -HXFAT_EPERM;
    if (file_busy(fs, &node.loc, 1)) return -HXFAT_EBUSY;
    const uint8_t mask = HXFAT_ATTR_RDONLY | HXFAT_ATTR_HIDDEN | HXFAT_ATTR_SYSTEM | HXFAT_ATTR_ARCHIVE;
    node.attr = (uint8_t)((node.attr & ~mask) | (attr & mask));
    rc = hxfat_begin_write(fs);
    if (!rc) rc = node_update(fs, &node);
    if (!rc) rc = hxfat_cache_flush(fs);
    return rc;
}

/* ============================================================
 *  Directories
 * ============================================================ */

int hxfat_opendir(HxFat *fs, HxFatDir *d, const char *path) {
    if (!fs || !fs->dev || !d || !path) return -HXFAT_EINVAL;
    HxFatNode parent, node;
    int rc = resolve(fs, path, &parent, &node, NULL, NULL, NULL);
    if (rc) return rc;
    if (!(node.attr & HXFAT_ATTR_DIR)) return -HXFAT_ENOTDIR;
    d->fs    = fs;
    d->chain = node.data;
    d->index = 0;
    return 0;
}

int hxfat_readdir(HxFatDir *d, HxFatStat *out) {
    if (!d || !d->fs || !d->fs->dev || !out) return -HXFAT_EINVAL;
    HxFat *fs = d->fs;
    HxFatFound f;
    int rc = dir_next(fs, &d->chain, &d->index, &f);
    if (rc <= 0) return rc;
    fs->name_len = f.nlen;
    fill_stat(fs, &f.node, out);
    return 1;
}
