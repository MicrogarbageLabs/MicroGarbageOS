/* ============================================================
 *  hxfat_fat.c — hxFAT's FAT12/16/32 layer: the BPB, FSInfo, the
 *  dirty flag, and directory entries (8.3 names plus long names).
 *  See docs/fat-design.md.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hxfat_internal.h"

#if HXFAT_ANY_FAT

/* ============================================================
 *  Boot sector and mount
 * ============================================================ */

int hxfat_fat_probe(const uint8_t *bs, uint32_t ss) {
    if (bs[510] != 0x55 || bs[511] != 0xAA) return 0;
    if (bs[0] != 0xEB && bs[0] != 0xE9) return 0;
    if (hxfat_rd16(bs + 11) != ss) return 0;
    uint8_t spc = bs[13];
    if (!spc || (spc & (spc - 1))) return 0;
    if (!hxfat_rd16(bs + 14) || !bs[16] || bs[16] > 4) return 0;
    if (bs[21] != 0xF0 && bs[21] < 0xF8) return 0;
    if (!hxfat_rd16(bs + 22) && !hxfat_rd32(bs + 36)) return 0;
    if (!hxfat_rd16(bs + 19) && !hxfat_rd32(bs + 32)) return 0;
    return 1;
}

int hxfat_fat_mount(HxFat *fs, const uint8_t *bs, uint64_t part) {
    uint32_t spc     = bs[13];
    uint32_t rsvd    = hxfat_rd16(bs + 14);
    uint32_t nfats   = bs[16];
    uint32_t rootent = hxfat_rd16(bs + 17);
    uint32_t fatsz   = hxfat_rd16(bs + 22) ? hxfat_rd16(bs + 22) : hxfat_rd32(bs + 36);
    uint32_t total   = hxfat_rd16(bs + 19) ? hxfat_rd16(bs + 19) : hxfat_rd32(bs + 32);
    uint32_t rootsec = (rootent * 32 + fs->ss - 1) >> fs->ss_shift;
    uint64_t data    = (uint64_t)rsvd + (uint64_t)nfats * fatsz + rootsec;
    if (total <= data) return -HXFAT_ENODEV;
    uint32_t clusters = (uint32_t)((total - data) / spc);

    uint8_t type = clusters < 4085 ? HXFAT_TYPE_FAT12 : clusters < 65525 ? HXFAT_TYPE_FAT16 : HXFAT_TYPE_FAT32;
    if ((type == HXFAT_TYPE_FAT12 && !HXFAT_FAT12) || (type == HXFAT_TYPE_FAT16 && !HXFAT_FAT16) ||
        (type == HXFAT_TYPE_FAT32 && !HXFAT_FAT32))
        return -HXFAT_ENOTSUP;
    if (type == HXFAT_TYPE_FAT32 && (rootent || hxfat_rd16(bs + 42) != 0)) return -HXFAT_ENODEV;
    if (type != HXFAT_TYPE_FAT32 && !rootent) return -HXFAT_ENODEV;

    /* A FAT too small for the clusters caps them. */
    uint64_t fat_entries = type == HXFAT_TYPE_FAT12 ? ((uint64_t)fatsz << fs->ss_shift) * 2 / 3
                         : ((uint64_t)fatsz << fs->ss_shift) / (type == HXFAT_TYPE_FAT16 ? 2 : 4);
    if (fat_entries < 3) return -HXFAT_ENODEV;
    if (clusters > fat_entries - 2) clusters = (uint32_t)(fat_entries - 2);

    fs->type         = type;
    fs->num_fats     = (uint8_t)nfats;
    fs->cs_shift     = (uint8_t)hxfat_log2(spc);
    fs->cbytes       = spc << fs->ss_shift;
    fs->fat_lba      = part + rsvd;
    fs->fat_sectors  = fatsz;
    fs->root_lba     = fs->fat_lba + (uint64_t)nfats * fatsz;
    fs->root_sectors = rootsec;
    fs->heap_lba     = part + data;
    fs->clusters     = clusters;
    fs->root_clus    = 0;
    if (type == HXFAT_TYPE_FAT32) {
        fs->root_clus = hxfat_rd32(bs + 44);
        if (!hxfat_clus_ok(fs, fs->root_clus)) return -HXFAT_EIO;
        uint32_t fsi = hxfat_rd16(bs + 48);
        if (fsi && fsi < rsvd) fs->fsinfo_lba = part + fsi;
    }

    /* The clean-shutdown bit in FAT[1] (FAT16 and FAT32). */
    if (type != HXFAT_TYPE_FAT12) {
        uint32_t v;
        int rc = hxfat_fat_raw(fs, 1, &v, 0, 0);
        if (rc) return rc;
        uint32_t clean = type == HXFAT_TYPE_FAT16 ? 0x8000u : 0x08000000u;
        fs->was_dirty = !(v & clean);
    }
    if (fs->fsinfo_lba) {
        int err = 0;
        const uint8_t *p = hxfat_cget(fs, fs->fsinfo_lba, HXFAT_CK_FAT, HXFAT_CG_READ, &err);
        if (!p) return err;
        if (hxfat_rd32(p) == 0x41615252u && hxfat_rd32(p + 484) == 0x61417272u &&
            hxfat_rd32(p + 508) == 0xAA550000u) {
            uint32_t fc = hxfat_rd32(p + 488), nf = hxfat_rd32(p + 492);
            if (!fs->was_dirty && fc <= clusters) fs->free_count = fc;
            if (hxfat_clus_ok(fs, nf)) fs->next_free = nf;
        } else {
            fs->fsinfo_lba = 0;
        }
    }
    return 0;
}

int hxfat_fat_set_dirty(HxFat *fs, int dirty) {
    if (fs->type == HXFAT_TYPE_FAT12) return 0;
    uint32_t v, clean = fs->type == HXFAT_TYPE_FAT16 ? 0x8000u : 0x08000000u;
    int rc = hxfat_fat_raw(fs, 1, &v, 0, 0);
    if (rc) return rc;
    v = dirty ? (v & ~clean) : (v | clean);
    return hxfat_fat_raw(fs, 1, NULL, 1, v);
}

int hxfat_fat_put_fsinfo(HxFat *fs) {
    if (!fs->fsinfo_lba) return 0;
    int err = 0;
    uint8_t *p = hxfat_cget(fs, fs->fsinfo_lba, HXFAT_CK_FAT, HXFAT_CG_WRITE, &err);
    if (!p) return err;
    hxfat_wr32(p + 488, fs->free_count);
    hxfat_wr32(p + 492, fs->next_free);
    fs->fsinfo_dirty = 0;
    return 0;
}

/* ============================================================
 *  Short (8.3) names
 * ============================================================ */

/* Code page 437, 0x80..0xFF: what bytes above ASCII in an 8.3 name
 * mean on a US-formatted volume. hxFAT only writes ASCII ones. */
static const uint16_t k_cp437[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
    0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
    0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
    0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
    0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4,
    0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
};

/* The NT case bits in byte 12: base and extension shown lower-case. */
#define NT_LOWER_BASE 0x08
#define NT_LOWER_EXT  0x10

int hxfat_sfn_text(const uint8_t *sfn, uint8_t nt, uint16_t *out) {
    int bl = 8, el = 3, n = 0;
    while (bl > 0 && sfn[bl - 1] == ' ') bl--;
    while (el > 0 && sfn[8 + el - 1] == ' ') el--;
    for (int i = 0; i < bl + el; i++) {
        int in_ext = i >= bl;
        uint8_t b = in_ext ? sfn[8 + i - bl] : sfn[i];
        if (i == 0 && b == 0x05) b = 0xE5;
        if (in_ext && i == bl) out[n++] = '.';
        uint16_t c = b < 0x80 ? b : k_cp437[b - 0x80];
        if (c >= 'A' && c <= 'Z' && (nt & (in_ext ? NT_LOWER_EXT : NT_LOWER_BASE))) c += 32;
        out[n++] = c;
    }
    return n;
}

static uint8_t sfn_checksum(const uint8_t *sfn) {
    uint8_t s = 0;
    for (int i = 0; i < 11; i++) s = (uint8_t)(((s & 1) << 7) + (s >> 1) + sfn[i]);
    return s;
}

static int sfn_char_ok(uint16_t c) {
    if (c >= 'A' && c <= 'Z') return 1;
    if (c >= 'a' && c <= 'z') return 1;
    if (c >= '0' && c <= '9') return 1;
    return c < 0x80 && c && strchr("$%'-_@~`!(){}^#&", (int)c) != NULL;
}

/* Does the name fit 8.3 as it is, with no long name? Case is kept
 * by the NT bits when each part is all one case. */
static int fits_83(const uint16_t *name, int len, uint8_t *sfn, uint8_t *nt) {
    if (len < 1 || len > 12) return 0;
    int dot = -1;
    for (int i = 0; i < len; i++)
        if (name[i] == '.') {
            if (dot >= 0) return 0;
            dot = i;
        }
    int bl = dot < 0 ? len : dot, el = dot < 0 ? 0 : len - dot - 1;
    if (bl < 1 || bl > 8 || el > 3 || (dot >= 0 && el == 0)) return 0;
    memset(sfn, ' ', 11);
    *nt = 0;
    for (int part = 0; part < 2; part++) {
        int from = part ? dot + 1 : 0, n = part ? el : bl, lower = 0, upper = 0;
        for (int i = 0; i < n; i++) {
            uint16_t c = name[from + i];
            if (!sfn_char_ok(c)) return 0;
            if (c >= 'a' && c <= 'z') { lower = 1; c -= 32; }
            else if (c >= 'A' && c <= 'Z') upper = 1;
            sfn[(part ? 8 : 0) + i] = (uint8_t)c;
        }
        if (lower && upper) return 0;
        if (lower) *nt |= part ? NT_LOWER_EXT : NT_LOWER_BASE;
    }
    return 1;
}

static int sfn_exists(HxFat *fs, const HxFatChain *dir, const uint8_t *sfn) {
    for (uint32_t idx = 0;; idx++) {
        uint8_t *e;
        int rc = hxfat_dir_entry(fs, dir, idx, HXFAT_CG_READ, &e);
        if (rc) return rc < 0 ? rc : 0;
        if (e[0] == 0x00) return 0;
        if (e[0] == 0xE5 || (e[11] & 0x3F) == 0x0F) continue;
        if (memcmp(e, sfn, 11) == 0) return 1;
    }
}

/* A unique short name for a long one: the basis name, then "~N" when
 * the basis lost something or is taken. */
static int make_sfn(HxFat *fs, const HxFatChain *dir, const uint16_t *name, int len, uint8_t *sfn) {
    uint8_t base[8], ext[3];
    int bl = 0, el = 0, lossy = 0, last_dot = -1, start = 0;
    for (int i = 0; i < len; i++)
        if (name[i] == '.') last_dot = i;
    while (start < len && (name[start] == '.' || name[start] == ' ')) { start++; lossy = 1; }
    if (last_dot < start) last_dot = -1;
    int base_end = last_dot < 0 ? len : last_dot;
    for (int pass = 0; pass < 2; pass++) {
        int from = pass ? last_dot + 1 : start, to = pass ? len : base_end;
        if (pass && last_dot < 0) break;
        uint8_t *dst = pass ? ext : base;
        int *dl = pass ? &el : &bl, cap = pass ? 3 : 8;
        for (int i = from; i < to; i++) {
            uint16_t c = name[i];
            if (c == ' ' || c == '.') { lossy = 1; continue; }
            if (c >= 'a' && c <= 'z') c -= 32;
            else if (!sfn_char_ok(c)) { c = '_'; lossy = 1; }
            if (*dl == cap) { lossy = 1; break; }
            dst[(*dl)++] = (uint8_t)c;
        }
    }
    if (!bl) { base[bl++] = '_'; lossy = 1; }
    memset(sfn, ' ', 11);
    memcpy(sfn, base, (size_t)bl);
    memcpy(sfn + 8, ext, (size_t)el);
    if (!lossy) {
        int rc = sfn_exists(fs, dir, sfn);
        if (rc <= 0) return rc;
    }
    /* ~1..~4 on the basis; then, as Windows does, two basis chars,
     * four hex digits of a hash of the long name, and ~1, so many
     * similar names don't each scan the directory hundreds of times. */
    uint16_t h = 0;
    for (int i = 0; i < len; i++) h = (uint16_t)(h * 37u + name[i]);
    for (uint32_t n = 1; n <= 4 + 65536; n++) {
        char tail[8];
        int tl = 0, keep;
        if (n <= 4) {
            tail[tl++] = '~';
            tail[tl++] = (char)('0' + n);
            keep = bl < 8 - tl ? bl : 8 - tl;
        } else {
            static const char hex[] = "0123456789ABCDEF";
            uint16_t v = (uint16_t)(h + (n - 5));
            for (int k = 3; k >= 0; k--) tail[tl++] = hex[(v >> (4 * k)) & 15];
            tail[tl++] = '~';
            tail[tl++] = '1';
            keep = bl < 2 ? bl : 2;
        }
        memset(sfn, ' ', 8);
        memcpy(sfn, base, (size_t)keep);
        memcpy(sfn + keep, tail, (size_t)tl);
        int rc = sfn_exists(fs, dir, sfn);
        if (rc < 0) return rc;
        if (!rc) return 0;
    }
    return -HXFAT_EEXIST;
}

/* ============================================================
 *  Directory entries
 * ============================================================ */

static const uint8_t k_lfn_off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

static uint32_t entry_clus(const HxFat *fs, const uint8_t *e) {
    uint32_t c = hxfat_rd16(e + 26);
    if (fs->type == HXFAT_TYPE_FAT32) c |= (uint32_t)hxfat_rd16(e + 20) << 16;
    return c;
}

int hxfat_fatdir_next(HxFat *fs, const HxFatChain *dir, uint32_t *pidx, HxFatFound *f) {
    uint32_t idx = *pidx, lfn_start = 0;
    int lfn_ok = 0, expect = 0, total = 0;
    uint8_t chk = 0;
    for (;; idx++) {
        uint8_t *e;
        int rc = hxfat_dir_entry(fs, dir, idx, HXFAT_CG_READ, &e);
        if (rc < 0) return rc;
        if (rc == 1 || e[0] == 0x00) { *pidx = idx; return 0; }
        if (e[0] == 0xE5) { lfn_ok = 0; continue; }
        uint8_t attr = e[11];
        if ((attr & 0x3F) == 0x0F) {
            uint8_t ord = e[0];
            if (ord & 0x40) {
                int n = ord & 0x1F;
                if (n < 1 || n > 20) { lfn_ok = 0; continue; }
                lfn_ok = 1;
                expect = n;
                total = n;
                chk = e[13];
                lfn_start = idx;
            } else if (!lfn_ok || ord != expect || e[13] != chk) {
                lfn_ok = 0;
                continue;
            }
            int base = (expect - 1) * 13;
            for (int k = 0; k < 13; k++) fs->name[base + k] = hxfat_rd16(e + k_lfn_off[k]);
            expect--;
            continue;
        }
        if ((attr & 0x08) || e[0] == '.') { lfn_ok = 0; continue; }   /* label, "." and ".." */

        memset(f, 0, sizeof *f);
        memcpy(f->sfn, e, 11);
        if (f->sfn[0] == 0x05) f->sfn[0] = 0xE5;
        f->has_sfn = 1;
        int nlen = -1;
        if (lfn_ok && expect == 0 && sfn_checksum(e) == chk) {
            nlen = total * 13;
            for (int i = 0; i < total * 13; i++)
                if (fs->name[i] == 0) { nlen = i; break; }
            if (nlen == 0 || nlen > 255) nlen = -1;
        }
        HxFatNode *n = &f->node;
        if (nlen >= 0) {
            n->loc.first = lfn_start;
        } else {
            nlen = hxfat_sfn_text(e, e[12], fs->name);
            n->loc.first = idx;
        }
        f->nlen = (uint16_t)nlen;
        n->attr = attr;
        n->data.clus = entry_clus(fs, e);
        n->data.size = (attr & HXFAT_ATTR_DIR) ? 0 : hxfat_rd32(e + 28);
        n->valid = n->data.size;
        n->mtime = (uint32_t)hxfat_rd16(e + 24) << 16 | hxfat_rd16(e + 22);
        n->loc.dir = *dir;
        n->loc.main = idx;
        n->loc.count = (uint8_t)(idx - n->loc.first + 1);
        *pidx = idx + 1;
        return 1;
    }
}

static void put_short(HxFat *fs, uint8_t *e, const HxFatNode *n) {
    e[11] = n->attr;
    hxfat_wr16(e + 18, (uint16_t)(n->mtime >> 16));            /* accessed */
    hxfat_wr16(e + 20, fs->type == HXFAT_TYPE_FAT32 ? (uint16_t)(n->data.clus >> 16) : 0);
    hxfat_wr16(e + 22, (uint16_t)n->mtime);
    hxfat_wr16(e + 24, (uint16_t)(n->mtime >> 16));
    hxfat_wr16(e + 26, (uint16_t)n->data.clus);
    hxfat_wr32(e + 28, (n->attr & HXFAT_ATTR_DIR) ? 0 : (uint32_t)n->data.size);
}

int hxfat_fatdir_add(HxFat *fs, HxFatNode *dir, const uint16_t *name, int len, HxFatNode *n) {
    uint8_t sfn[11], nt = 0;
    int need_lfn = !fits_83(name, len, sfn, &nt);
    if (need_lfn) {
        nt = 0;
        int rc = make_sfn(fs, &dir->data, name, len, sfn);
        if (rc) return rc;
    }
    uint32_t cnt = need_lfn ? (uint32_t)(len + 12) / 13 + 1 : 1, slot;
    int rc = hxfat_dir_find_free(fs, dir, cnt, &slot);
    if (rc) return rc;
    uint8_t chk = sfn_checksum(sfn);
    for (uint32_t i = 0; i + 1 < cnt; i++) {
        uint8_t *e;
        rc = hxfat_dir_entry(fs, &dir->data, slot + i, HXFAT_CG_WRITE, &e);
        if (rc) return rc < 0 ? rc : -HXFAT_EIO;
        uint32_t ord = cnt - 1 - i;
        memset(e, 0, 32);
        e[0]  = (uint8_t)(ord | (i == 0 ? 0x40 : 0));
        e[11] = 0x0F;
        e[13] = chk;
        for (int k = 0; k < 13; k++) {
            int p = (int)(ord - 1) * 13 + k;
            uint16_t c = p < len ? name[p] : p == len ? 0x0000 : 0xFFFF;
            hxfat_wr16(e + k_lfn_off[k], c);
        }
    }
    uint8_t *e;
    rc = hxfat_dir_entry(fs, &dir->data, slot + cnt - 1, HXFAT_CG_WRITE, &e);
    if (rc) return rc < 0 ? rc : -HXFAT_EIO;
    memset(e, 0, 32);
    memcpy(e, sfn, 11);
    if (e[0] == 0xE5) e[0] = 0x05;
    e[12] = nt;
    hxfat_wr16(e + 14, (uint16_t)n->mtime);                    /* created */
    hxfat_wr16(e + 16, (uint16_t)(n->mtime >> 16));
    put_short(fs, e, n);
    n->loc.dir   = dir->data;
    n->loc.first = slot;
    n->loc.main  = slot + cnt - 1;
    n->loc.count = (uint8_t)cnt;
    if (!(n->attr & HXFAT_ATTR_DIR)) n->valid = n->data.size;
    return 0;
}

int hxfat_fatdir_update(HxFat *fs, const HxFatNode *n) {
    uint8_t *e;
    int rc = hxfat_dir_entry(fs, &n->loc.dir, n->loc.main, HXFAT_CG_WRITE, &e);
    if (rc) return rc < 0 ? rc : -HXFAT_EIO;
    put_short(fs, e, n);
    return 0;
}

int hxfat_fatdir_remove(HxFat *fs, const HxFatLoc *loc) {
    for (uint32_t i = loc->first; i <= loc->main; i++) {
        uint8_t *e;
        int rc = hxfat_dir_entry(fs, &loc->dir, i, HXFAT_CG_WRITE, &e);
        if (rc) return rc < 0 ? rc : -HXFAT_EIO;
        e[0] = 0xE5;
    }
    return 0;
}

static void put_dot(uint8_t *e, const char *nm, uint32_t clus, uint32_t mtime, int fat32) {
    memset(e, 0, 32);
    memset(e, ' ', 11);
    memcpy(e, nm, strlen(nm));
    e[11] = HXFAT_ATTR_DIR;
    hxfat_wr16(e + 14, (uint16_t)mtime);
    hxfat_wr16(e + 16, (uint16_t)(mtime >> 16));
    hxfat_wr16(e + 18, (uint16_t)(mtime >> 16));
    hxfat_wr16(e + 20, fat32 ? (uint16_t)(clus >> 16) : 0);
    hxfat_wr16(e + 22, (uint16_t)mtime);
    hxfat_wr16(e + 24, (uint16_t)(mtime >> 16));
    hxfat_wr16(e + 26, (uint16_t)clus);
}

int hxfat_fatdir_dots(HxFat *fs, uint32_t clus, uint32_t parent_clus, uint32_t mtime) {
    int err = 0;
    uint8_t *p = hxfat_cget(fs, hxfat_clus_lba(fs, clus), HXFAT_CK_DIR, HXFAT_CG_WRITE, &err);
    if (!p) return err;
    int fat32 = fs->type == HXFAT_TYPE_FAT32;
    put_dot(p, ".", clus, mtime, fat32);
    put_dot(p + 32, "..", parent_clus, mtime, fat32);
    return 0;
}

int hxfat_fatdir_set_parent(HxFat *fs, uint32_t clus, uint32_t parent_clus) {
    int err = 0;
    uint8_t *p = hxfat_cget(fs, hxfat_clus_lba(fs, clus), HXFAT_CK_DIR, HXFAT_CG_WRITE, &err);
    if (!p) return err;
    uint8_t *e = p + 32;
    if (e[0] != '.' || e[1] != '.') return 0;
    hxfat_wr16(e + 20, fs->type == HXFAT_TYPE_FAT32 ? (uint16_t)(parent_clus >> 16) : 0);
    hxfat_wr16(e + 26, (uint16_t)parent_clus);
    return 0;
}

#endif /* HXFAT_ANY_FAT */
