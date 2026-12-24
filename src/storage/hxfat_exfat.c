/* ============================================================
 *  hxfat_exfat.c — hxFAT's exFAT layer: the boot region, the
 *  allocation bitmap, the up-case table and directory entry sets.
 *  Compiled in only with HXFAT_EXFAT=1 (see hxfat_config.h for why
 *  it is off by default). hxfat_ex_probe is always here, so a build
 *  without exFAT can still say -HXFAT_ENOTSUP rather than "no
 *  filesystem".
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hxfat_internal.h"

int hxfat_ex_probe(const uint8_t *bs) {
    return memcmp(bs + 3, "EXFAT   ", 8) == 0 && bs[510] == 0x55 && bs[511] == 0xAA;
}

#if HXFAT_EXFAT

static uint16_t rot16(uint16_t chk, uint8_t b) {
    return (uint16_t)(((chk & 1) ? 0x8000u : 0) + (chk >> 1) + b);
}

static uint32_t rot32(uint32_t chk, uint8_t b) {
    return ((chk & 1) ? 0x80000000u : 0) + (chk >> 1) + b;
}

/* ============================================================
 *  Up-case table
 * ============================================================ */

/* Entry i of the (possibly compressed) table: 0, 1 past its end, or
 * -errno. */
static int upcase_entry(HxFat *fs, uint32_t i, uint16_t *v) {
    uint64_t off = (uint64_t)i * 2;
    if (off + 2 > fs->upcase_bytes) return 1;
    HxFatChain ch = { fs->upcase_clus, 0, fs->upcase_bytes };
    uint64_t lba;
    int rc = hxfat_chain_lba(fs, &ch, off, &lba);
    if (rc) return rc;
    int err = 0;
    const uint8_t *p = hxfat_cget(fs, lba, HXFAT_CK_DATA, HXFAT_CG_READ, &err);
    if (!p) return err;
    *v = hxfat_rd16(p + (off & (fs->ss - 1)));
    return 0;
}

/* Walk the table: 0xFFFF n is a run of n identity mappings. Fills
 * lo[] with the first 128 mappings, or returns the mapping of c. */
static uint16_t upcase_walk(HxFat *fs, uint16_t c, uint16_t *lo) {
    uint32_t ch = 0, i = 0;
    for (;;) {
        if (lo ? ch >= 128 : ch > c) return c;
        uint16_t v;
        if (upcase_entry(fs, i, &v)) break;
        if (v == 0xFFFF) {
            uint16_t n;
            if (upcase_entry(fs, i + 1, &n) == 0) {
                if (lo) {
                    for (uint32_t k = ch; k < ch + n && k < 128; k++) lo[k] = (uint16_t)k;
                } else if (c < ch + n) {
                    return c;
                }
                ch += n;
                i += 2;
                continue;
            }
        }
        if (lo) lo[ch] = v;
        else if (ch == c) return v;
        ch++;
        i++;
    }
    if (lo)
        for (; ch < 128; ch++) lo[ch] = (uint16_t)ch;
    return c;
}

uint16_t hxfat_ex_upcase(HxFat *fs, uint16_t c) {
    if (c < 128) return fs->upcase_lo[c];
    return upcase_walk(fs, c, NULL);
}

/* ============================================================
 *  Allocation bitmap
 * ============================================================ */

int hxfat_ex_bit(HxFat *fs, uint32_t c, int set, int val) {
    if (!hxfat_clus_ok(fs, c)) return -HXFAT_EIO;
    uint32_t b = c - 2;
    uint64_t off = b >> 3, lba;
    int rc = hxfat_chain_lba(fs, &fs->bitmap, off, &lba);
    if (rc) return rc < 0 ? rc : -HXFAT_EIO;
    int err = 0;
    uint8_t *p = hxfat_cget(fs, lba, HXFAT_CK_BITMAP, set ? HXFAT_CG_WRITE : HXFAT_CG_READ, &err);
    if (!p) return err;
    uint8_t *byte = p + (off & (fs->ss - 1)), mask = (uint8_t)(1u << (b & 7));
    if (!set) return (*byte & mask) != 0;
    if (val) *byte |= mask;
    else     *byte = (uint8_t)(*byte & ~mask);
    return 0;
}

int hxfat_ex_count_free(HxFat *fs, uint32_t *out) {
    uint32_t used = 0, nbytes = (fs->clusters + 7) / 8;
    for (uint32_t off = 0; off < nbytes;) {
        uint64_t lba;
        int rc = hxfat_chain_lba(fs, &fs->bitmap, off, &lba);
        if (rc) return rc < 0 ? rc : -HXFAT_EIO;
        int err = 0;
        const uint8_t *p = hxfat_cget(fs, lba, HXFAT_CK_BITMAP, HXFAT_CG_READ, &err);
        if (!p) return err;
        uint32_t s = off & (fs->ss - 1), n = fs->ss - s;
        if (n > nbytes - off) n = nbytes - off;
        for (uint32_t j = 0; j < n; j++) {
            uint8_t b = p[s + j];
            if (off + j == nbytes - 1 && (fs->clusters & 7)) b &= (uint8_t)((1u << (fs->clusters & 7)) - 1);
            while (b) { used += b & 1; b >>= 1; }
        }
        off += n;
    }
    *out = fs->clusters - used;
    return 0;
}

/* ============================================================
 *  Mount and the dirty flag
 * ============================================================ */

int hxfat_ex_mount(HxFat *fs, const uint8_t *bs, uint64_t part) {
    uint32_t ss_shift = bs[108], cs_shift = bs[109];
    if ((1u << ss_shift) != fs->ss || ss_shift + cs_shift > 25) return -HXFAT_ENODEV;
    for (int i = 11; i < 64; i++)
        if (bs[i]) return -HXFAT_ENODEV;
    uint32_t fat_off  = hxfat_rd32(bs + 80), fat_len = hxfat_rd32(bs + 84);
    uint32_t heap_off = hxfat_rd32(bs + 88), ccount  = hxfat_rd32(bs + 92);
    uint32_t root     = hxfat_rd32(bs + 96);
    uint16_t vflags   = hxfat_rd16(bs + 106);
    uint8_t  nfats    = bs[110];
    if (nfats < 1 || nfats > 2 || ccount < 1 || ccount > 0xFFFFFFF5u) return -HXFAT_ENODEV;

    fs->type        = HXFAT_TYPE_EXFAT;
    fs->num_fats    = 1;
    fs->cs_shift    = (uint8_t)cs_shift;
    fs->cbytes      = 1u << (ss_shift + cs_shift);
    fs->fat_lba     = part + fat_off;
    fs->fat_sectors = fat_len;
    fs->heap_lba    = part + heap_off;
    fs->clusters    = ccount;
    fs->root_clus   = root;
    fs->was_dirty   = (vflags & 2) != 0;
    if ((uint64_t)fat_len << ss_shift < ((uint64_t)ccount + 2) * 4) return -HXFAT_ENODEV;
    if (nfats == 2) {
        /* TexFAT: read the active FAT, never write. */
        if (vflags & 1) fs->fat_lba += fat_len;
        fs->rdonly = 1;
    }
    if (!hxfat_clus_ok(fs, root)) return -HXFAT_EIO;

    /* Boot checksum: sectors 0..10, less VolumeFlags and PercentInUse. */
    uint32_t chk = 0;
    for (uint32_t s = 0; s < 11; s++) {
        int err = 0;
        const uint8_t *p = hxfat_cget(fs, part + s, HXFAT_CK_DATA, HXFAT_CG_READ, &err);
        if (!p) return err;
        for (uint32_t i = 0; i < fs->ss; i++) {
            if (s == 0 && (i == 106 || i == 107 || i == 112)) continue;
            chk = rot32(chk, p[i]);
        }
    }
    {
        int err = 0;
        const uint8_t *p = hxfat_cget(fs, part + 11, HXFAT_CK_DATA, HXFAT_CG_READ, &err);
        if (!p) return err;
        if (hxfat_rd32(p) != chk) return -HXFAT_EIO;
    }

    /* The root holds the bitmap and the up-case table. */
    HxFatChain rch = { root, 0, 0 };
    for (uint32_t idx = 0; idx < 65536; idx++) {
        uint8_t *e;
        int rc = hxfat_dir_entry(fs, &rch, idx, HXFAT_CG_READ, &e);
        if (rc < 0) return rc;
        if (rc == 1 || e[0] == 0x00) break;
        if (e[0] == 0x81 && !(e[1] & 1)) {
            fs->bitmap.clus = hxfat_rd32(e + 20);
            fs->bitmap.size = hxfat_rd64(e + 24);
        } else if (e[0] == 0x82) {
            fs->upcase_clus  = hxfat_rd32(e + 20);
            fs->upcase_bytes = (uint32_t)hxfat_rd64(e + 24);
        }
    }
    if (!hxfat_clus_ok(fs, fs->bitmap.clus) || fs->bitmap.size < (fs->clusters + 7) / 8 ||
        !hxfat_clus_ok(fs, fs->upcase_clus) || fs->upcase_bytes < 2 || fs->upcase_bytes > 0x20000)
        return -HXFAT_EIO;
    upcase_walk(fs, 0, fs->upcase_lo);
    return 0;
}

int hxfat_ex_set_dirty(HxFat *fs, int dirty) {
    int err = 0;
    uint8_t *p = hxfat_cget(fs, fs->part_lba, HXFAT_CK_FAT, HXFAT_CG_WRITE, &err);
    if (!p) return err;
    uint16_t f = hxfat_rd16(p + 106);
    f = dirty ? (uint16_t)(f | 2) : (uint16_t)(f & ~2);
    hxfat_wr16(p + 106, f);
    if (!dirty)
        p[112] = fs->free_count == HXFAT_UNKNOWN
                     ? 0xFF
                     : (uint8_t)(((uint64_t)(fs->clusters - fs->free_count) * 100) / fs->clusters);
    return 0;
}

/* ============================================================
 *  Directory entry sets
 *
 *  File (0x85) · Stream extension (0xC0) · File name (0xC1) × n,
 *  with a checksum over the set in the File entry.
 * ============================================================ */

static uint8_t stream_flags(const HxFatNode *n) {
    return (uint8_t)(0x01 | (n->data.clus && n->data.contig ? 0x02 : 0));
}

static int set_checksum(HxFat *fs, const HxFatLoc *loc) {
    uint16_t chk = 0;
    for (uint32_t k = 0; k < loc->count; k++) {
        uint8_t *e;
        int rc = hxfat_dir_entry(fs, &loc->dir, loc->first + k, HXFAT_CG_READ, &e);
        if (rc) return rc < 0 ? rc : -HXFAT_EIO;
        for (int i = 0; i < 32; i++) {
            if (k == 0 && (i == 2 || i == 3)) continue;
            chk = rot16(chk, e[i]);
        }
    }
    uint8_t *e;
    int rc = hxfat_dir_entry(fs, &loc->dir, loc->first, HXFAT_CG_WRITE, &e);
    if (rc) return rc < 0 ? rc : -HXFAT_EIO;
    hxfat_wr16(e + 2, chk);
    return 0;
}

int hxfat_exdir_next(HxFat *fs, const HxFatChain *dir, uint32_t *pidx, HxFatFound *f) {
    uint32_t idx = *pidx;
    for (;;) {
        uint8_t *e;
        int rc = hxfat_dir_entry(fs, dir, idx, HXFAT_CG_READ, &e);
        if (rc < 0) return rc;
        if (rc == 1 || e[0] == 0x00) { *pidx = idx; return 0; }
        if (e[0] != 0x85 || e[1] < 2 || e[1] > 254) { idx++; continue; }
        uint32_t sc = e[1], mtime = hxfat_rd32(e + 12);
        uint16_t want = hxfat_rd16(e + 2), chk = 0;
        uint8_t attr = (uint8_t)hxfat_rd16(e + 4);
        for (int i = 0; i < 32; i++)
            if (i != 2 && i != 3) chk = rot16(chk, e[i]);
        int ok = 1;
        uint32_t nl = 0, got = 0, fc = 0, hash = 0;
        uint8_t sflags = 0;
        uint64_t vdl = 0, dl = 0;
        for (uint32_t k = 1; k <= sc; k++) {
            rc = hxfat_dir_entry(fs, dir, idx + k, HXFAT_CG_READ, &e);
            if (rc < 0) return rc;
            if (rc == 1) { ok = 0; break; }
            for (int i = 0; i < 32; i++) chk = rot16(chk, e[i]);
            if (k == 1) {
                if (e[0] != 0xC0) { ok = 0; break; }
                sflags = e[1];
                nl  = e[3];
                hash = hxfat_rd16(e + 4);
                vdl = hxfat_rd64(e + 8);
                fc  = hxfat_rd32(e + 20);
                dl  = hxfat_rd64(e + 24);
            } else if (k - 2 < (nl + 14) / 15) {
                if (e[0] != 0xC1) { ok = 0; break; }
                for (uint32_t j = 0; j < 15 && got < nl; j++) fs->name[got++] = hxfat_rd16(e + 2 + 2 * j);
            }
        }
        if (!ok || chk != want || nl == 0 || got < nl || vdl > dl) { idx++; continue; }
        memset(f, 0, sizeof *f);
        f->nlen = (uint16_t)nl;
        f->hash = (uint16_t)hash;
        HxFatNode *n = &f->node;
        n->attr        = attr;
        n->mtime       = mtime;
        n->data.clus   = (sflags & 1) ? fc : 0;
        n->data.contig = (sflags & 2) ? 1 : 0;
        n->data.size   = dl;
        n->valid       = vdl;
        n->loc.dir     = *dir;
        n->loc.first   = idx;
        n->loc.main    = idx;
        n->loc.count   = (uint8_t)(sc + 1);
        *pidx = idx + sc + 1;
        return 1;
    }
}

uint16_t hxfat_ex_name_hash(HxFat *fs, const uint16_t *name, int len) {
    uint16_t hash = 0;
    for (int i = 0; i < len; i++) {
        uint16_t u = hxfat_ex_upcase(fs, name[i]);
        hash = rot16(hash, (uint8_t)u);
        hash = rot16(hash, (uint8_t)(u >> 8));
    }
    return hash;
}

int hxfat_exdir_add(HxFat *fs, HxFatNode *dir, const uint16_t *name, int len, HxFatNode *n) {
    if (len < 1 || len > 255) return -HXFAT_ENAMETOOLONG;
    uint16_t hash = hxfat_ex_name_hash(fs, name, len);
    uint32_t names = (uint32_t)(len + 14) / 15, cnt = 2 + names, slot;
    int rc = hxfat_dir_find_free(fs, dir, cnt, &slot);
    if (rc) return rc;

    /* Names and stream first, the File entry (which makes the set
     * live) last. */
    for (uint32_t k = 0; k < names; k++) {
        uint8_t *e;
        rc = hxfat_dir_entry(fs, &dir->data, slot + 2 + k, HXFAT_CG_WRITE, &e);
        if (rc) return rc < 0 ? rc : -HXFAT_EIO;
        memset(e, 0, 32);
        e[0] = 0xC1;
        for (uint32_t j = 0; j < 15; j++) {
            uint32_t p = k * 15 + j;
            hxfat_wr16(e + 2 + 2 * j, p < (uint32_t)len ? name[p] : 0);
        }
    }
    uint8_t *e;
    rc = hxfat_dir_entry(fs, &dir->data, slot + 1, HXFAT_CG_WRITE, &e);
    if (rc) return rc < 0 ? rc : -HXFAT_EIO;
    memset(e, 0, 32);
    e[0] = 0xC0;
    e[1] = stream_flags(n);
    e[3] = (uint8_t)len;
    hxfat_wr16(e + 4, hash);
    hxfat_wr64(e + 8, n->valid);
    hxfat_wr32(e + 20, n->data.clus);
    hxfat_wr64(e + 24, n->data.size);

    rc = hxfat_dir_entry(fs, &dir->data, slot, HXFAT_CG_WRITE, &e);
    if (rc) return rc < 0 ? rc : -HXFAT_EIO;
    memset(e, 0, 32);
    e[0] = 0x85;
    e[1] = (uint8_t)(cnt - 1);
    hxfat_wr16(e + 4, n->attr);
    hxfat_wr32(e + 8, n->mtime);
    hxfat_wr32(e + 12, n->mtime);
    hxfat_wr32(e + 16, n->mtime);

    n->loc.dir   = dir->data;
    n->loc.first = slot;
    n->loc.main  = slot;
    n->loc.count = (uint8_t)cnt;
    return set_checksum(fs, &n->loc);
}

int hxfat_exdir_update(HxFat *fs, const HxFatNode *n) {
    uint8_t *e;
    int rc = hxfat_dir_entry(fs, &n->loc.dir, n->loc.first + 1, HXFAT_CG_WRITE, &e);
    if (rc) return rc < 0 ? rc : -HXFAT_EIO;
    if (e[0] != 0xC0) return -HXFAT_EIO;
    e[1] = stream_flags(n);
    hxfat_wr64(e + 8, n->valid);
    hxfat_wr32(e + 20, n->data.clus);
    hxfat_wr64(e + 24, n->data.size);
    rc = hxfat_dir_entry(fs, &n->loc.dir, n->loc.first, HXFAT_CG_WRITE, &e);
    if (rc) return rc < 0 ? rc : -HXFAT_EIO;
    hxfat_wr16(e + 4, n->attr);
    hxfat_wr32(e + 12, n->mtime);
    hxfat_wr32(e + 16, n->mtime);
    e[21] = 0;
    return set_checksum(fs, &n->loc);
}

int hxfat_exdir_remove(HxFat *fs, const HxFatLoc *loc) {
    for (uint32_t k = 0; k < loc->count; k++) {
        uint8_t *e;
        int rc = hxfat_dir_entry(fs, &loc->dir, loc->first + k, HXFAT_CG_WRITE, &e);
        if (rc) return rc < 0 ? rc : -HXFAT_EIO;
        e[0] &= 0x7F;
    }
    return 0;
}

#endif /* HXFAT_EXFAT */
