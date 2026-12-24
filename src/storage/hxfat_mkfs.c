/* ============================================================
 *  hxfat_mkfs.c — formatting FAT12/16/32 and exFAT volumes.
 *  Compiled in with HXFAT_MKFS (the default); each format only when
 *  it is compiled in too.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hxfat_internal.h"

#if HXFAT_MKFS

typedef struct {
    const BlockDev *dev;
    uint8_t  *work;
    uint32_t  wsec;       /* sectors the work buffer holds */
    uint32_t  ss;
} Mk;

static int mk_write(Mk *m, uint64_t lba, const void *buf, uint32_t n) {
    int rc = m->dev->write(m->dev->ctx, lba, buf, n);
    return rc ? (rc < 0 ? rc : -HXFAT_EIO) : 0;
}

static int mk_zero(Mk *m, uint64_t lba, uint64_t n) {
    memset(m->work, 0, (size_t)m->wsec * m->ss);
    while (n) {
        uint32_t k = n > m->wsec ? m->wsec : (uint32_t)n;
        int rc = mk_write(m, lba, m->work, k);
        if (rc) return rc;
        lba += k;
        n -= k;
    }
    return 0;
}

static uint8_t *mk_sector(Mk *m) {
    memset(m->work, 0, m->ss);
    return m->work;
}

#if HXFAT_ANY_FAT
static int label_11(const char *label, uint8_t *out) {
    memset(out, ' ', 11);
    if (!label) { memcpy(out, "NO NAME    ", 11); return 0; }
    size_t n = strlen(label);
    if (n > 11) return -HXFAT_EINVAL;
    for (size_t i = 0; i < n; i++) {
        char c = label[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if ((unsigned char)c < 0x20 || (unsigned char)c >= 0x7F || strchr("\"*+,./:;<=>?[\\]|", c))
            return -HXFAT_EINVAL;
        out[i] = (uint8_t)c;
    }
    return 0;
}
#endif

/* ============================================================
 *  FAT12/16/32
 * ============================================================ */

#if HXFAT_ANY_FAT

typedef struct {
    uint8_t  type;
    uint32_t spc, rsvd, nfats, root_ents, root_sec, fatsz, clusters;
} FatLayout;

static uint64_t fat_bytes(uint8_t type, uint64_t entries) {
    return type == HXFAT_TYPE_FAT12 ? (entries * 3 + 1) / 2 : entries * (type == HXFAT_TYPE_FAT16 ? 2 : 4);
}

static int fat_layout_spc(uint8_t type, uint32_t ss, uint64_t vol, uint32_t spc, FatLayout *L) {
    L->type      = type;
    L->spc       = spc;
    L->nfats     = 2;
    L->rsvd      = type == HXFAT_TYPE_FAT32 ? 32 : 1;
    L->root_ents = type == HXFAT_TYPE_FAT32 ? 0 : type == HXFAT_TYPE_FAT12 && vol < 8192 ? 224 : 512;
    uint32_t per = ss / 32;
    L->root_ents = (L->root_ents + per - 1) / per * per;
    L->root_sec  = L->root_ents * 32 / ss;
    if (vol > 0xFFFFFFFFu) return -HXFAT_EINVAL;
    uint32_t fatsz = 1;
    for (int iter = 0; iter < 64; iter++) {
        uint64_t meta = (uint64_t)L->rsvd + (uint64_t)L->nfats * fatsz + L->root_sec;
        if (meta >= vol) return -HXFAT_EINVAL;
        uint64_t cl = (vol - meta) / spc;
        uint64_t need = (fat_bytes(type, cl + 2) + ss - 1) / ss;
        if (need <= fatsz) break;
        fatsz = (uint32_t)need;
    }
    /* Start the data region on a cluster boundary. */
    uint64_t meta = (uint64_t)L->rsvd + (uint64_t)L->nfats * fatsz + L->root_sec;
    if (type == HXFAT_TYPE_FAT32) L->rsvd += (uint32_t)((spc - meta % spc) % spc);
    meta = (uint64_t)L->rsvd + (uint64_t)L->nfats * fatsz + L->root_sec;
    if (meta >= vol) return -HXFAT_EINVAL;
    uint64_t cl = (vol - meta) / spc;
    L->fatsz    = fatsz;
    L->clusters = (uint32_t)cl;
    switch (type) {
    case HXFAT_TYPE_FAT12: return cl >= 1 && cl < 4085 ? 0 : -HXFAT_EINVAL;
    case HXFAT_TYPE_FAT16: return cl >= 4085 && cl < 65525 ? 0 : -HXFAT_EINVAL;
    default:               return cl >= 65525 && cl < 0x0FFFFFF5u ? 0 : -HXFAT_EINVAL;
    }
}

static int fat_layout(uint8_t type, uint32_t ss, uint64_t vol, uint32_t cbytes, FatLayout *L) {
    if (cbytes) {
        if (cbytes < ss || cbytes > 65536 || (cbytes & (cbytes - 1))) return -HXFAT_EINVAL;
        return fat_layout_spc(type, ss, vol, cbytes / ss, L);
    }
    uint64_t bytes = vol * ss;
    uint32_t want = 512;
    if (type == HXFAT_TYPE_FAT32) {
        want = bytes <= (260ull << 20) ? 512 : bytes <= (8ull << 30) ? 4096 : bytes <= (16ull << 30) ? 8192
             : bytes <= (32ull << 30) ? 16384 : 32768;
    } else if (type == HXFAT_TYPE_FAT16) {
        want = bytes <= (16ull << 20) ? 1024 : bytes <= (128ull << 20) ? 2048 : bytes <= (256ull << 20) ? 4096
             : bytes <= (512ull << 20) ? 8192 : bytes <= (1ull << 30) ? 16384 : 32768;
    }
    if (want < ss) want = ss;
    /* The preferred size first, then smaller, then larger. */
    for (uint32_t cb = want; cb >= ss; cb >>= 1)
        if (fat_layout_spc(type, ss, vol, cb / ss, L) == 0) return 0;
    for (uint32_t cb = want << 1; cb <= 65536; cb <<= 1)
        if (fat_layout_spc(type, ss, vol, cb / ss, L) == 0) return 0;
    return -HXFAT_EINVAL;
}

static int mkfs_fat(Mk *m, const FatLayout *L, uint64_t part, uint64_t vol, const HxFatMkfsOpts *o,
                    uint32_t serial) {
    uint32_t ss = m->ss;
    uint8_t lab[11];
    int rc = label_11(o->label, lab);
    if (rc) return rc;
    uint64_t fat_lba = part + L->rsvd;
    uint64_t root_lba = fat_lba + (uint64_t)L->nfats * L->fatsz;
    uint64_t heap = root_lba + L->root_sec;
    int fat32 = L->type == HXFAT_TYPE_FAT32;

    /* Reserved region, FATs, the fixed root or FAT32's root cluster. */
    rc = mk_zero(m, part, (uint64_t)L->rsvd + (uint64_t)L->nfats * L->fatsz + L->root_sec);
    if (!rc && fat32) rc = mk_zero(m, heap, L->spc);
    if (rc) return rc;

    uint8_t *b = mk_sector(m);
    b[0] = 0xEB; b[1] = fat32 ? 0x58 : 0x3C; b[2] = 0x90;
    memcpy(b + 3, "HXFAT1.0", 8);
    hxfat_wr16(b + 11, (uint16_t)ss);
    b[13] = (uint8_t)L->spc;
    hxfat_wr16(b + 14, (uint16_t)L->rsvd);
    b[16] = (uint8_t)L->nfats;
    hxfat_wr16(b + 17, (uint16_t)L->root_ents);
    if (!fat32 && vol < 65536) hxfat_wr16(b + 19, (uint16_t)vol);
    else                       hxfat_wr32(b + 32, (uint32_t)vol);
    b[21] = 0xF8;
    if (!fat32) hxfat_wr16(b + 22, (uint16_t)L->fatsz);
    hxfat_wr16(b + 24, 63);
    hxfat_wr16(b + 26, 255);
    hxfat_wr32(b + 28, (uint32_t)part);
    uint8_t *x = b + 36;
    if (fat32) {
        hxfat_wr32(b + 36, L->fatsz);
        hxfat_wr32(b + 44, 2);      /* root cluster */
        hxfat_wr16(b + 48, 1);      /* FSInfo */
        hxfat_wr16(b + 50, 6);      /* backup boot sector */
        x = b + 64;
    }
    x[0] = 0x80;
    x[2] = 0x29;
    hxfat_wr32(x + 3, serial);
    memcpy(x + 7, lab, 11);
    memcpy(x + 18, L->type == HXFAT_TYPE_FAT12 ? "FAT12   " : L->type == HXFAT_TYPE_FAT16 ? "FAT16   " : "FAT32   ", 8);
    b[510] = 0x55; b[511] = 0xAA;
    rc = mk_write(m, part, b, 1);
    if (!rc && fat32) rc = mk_write(m, part + 6, b, 1);
    if (rc) return rc;

    if (fat32) {
        b = mk_sector(m);
        hxfat_wr32(b, 0x41615252u);
        hxfat_wr32(b + 484, 0x61417272u);
        hxfat_wr32(b + 488, L->clusters - 1);
        hxfat_wr32(b + 492, 3);
        hxfat_wr32(b + 508, 0xAA550000u);
        rc = mk_write(m, part + 1, b, 1);
        if (!rc) rc = mk_write(m, part + 7, b, 1);
        if (rc) return rc;
    }

    /* FAT[0] = media, FAT[1] = end of chain with the clean bits set,
     * FAT32's FAT[2] = the root's one cluster. */
    b = mk_sector(m);
    if (L->type == HXFAT_TYPE_FAT12) {
        b[0] = 0xF8; b[1] = 0xFF; b[2] = 0xFF;
    } else if (L->type == HXFAT_TYPE_FAT16) {
        hxfat_wr16(b, 0xFFF8); hxfat_wr16(b + 2, 0xFFFF);
    } else {
        hxfat_wr32(b, 0x0FFFFFF8u); hxfat_wr32(b + 4, 0x0FFFFFFFu); hxfat_wr32(b + 8, 0x0FFFFFFFu);
    }
    for (uint32_t k = 0; k < L->nfats; k++) {
        rc = mk_write(m, fat_lba + (uint64_t)k * L->fatsz, b, 1);
        if (rc) return rc;
    }

    if (o->label) {
        b = mk_sector(m);
        memcpy(b, lab, 11);
        b[11] = 0x08;
        rc = mk_write(m, fat32 ? heap : root_lba, b, 1);
        if (rc) return rc;
    }
    return 0;
}

#endif /* HXFAT_ANY_FAT */

/* ============================================================
 *  exFAT
 * ============================================================ */

#if HXFAT_EXFAT

/* The smallest legal up-case table: a..z → A..Z, the rest identity,
 * compressed (0xFFFF n = n identity entries). Lookups on the volume
 * fold ASCII only; that is what Windows' own minimal table does. */
static const uint16_t k_upcase[] = {
    0xFFFF, 0x0061,
    'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M',
    'N', 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z',
    0xFFFF, 0xFF85,
};

static uint32_t rot32(uint32_t chk, uint8_t b) { return ((chk & 1) ? 0x80000000u : 0) + (chk >> 1) + b; }

static int mkfs_exfat(Mk *m, uint64_t part, uint64_t vol, const HxFatMkfsOpts *o, uint32_t serial,
                      uint32_t *clusters_out) {
    uint32_t ss = m->ss, ss_shift = hxfat_log2(ss);
    if (vol < (1u << 20) / ss) return -HXFAT_EINVAL;
    uint64_t bytes = vol * ss;
    uint32_t cb = o->cluster_bytes;
    if (!cb) cb = bytes <= (256ull << 20) ? 4096 : bytes <= (32ull << 30) ? 32768 : 131072;
    if (cb < ss) cb = ss;
    if ((cb & (cb - 1)) || cb > (32u << 20)) return -HXFAT_EINVAL;
    uint32_t spc = cb / ss, cs_shift = hxfat_log2(spc);

    uint32_t fat_off = 24, fat_len = 1, heap_off = 0;
    uint64_t clusters = 0;
    for (int iter = 0; iter < 16; iter++) {
        heap_off = (fat_off + fat_len + spc - 1) / spc * spc;
        if (heap_off >= vol) return -HXFAT_EINVAL;
        clusters = (vol - heap_off) / spc;
        if (clusters > 0xFFFFFFF5u) clusters = 0xFFFFFFF5u;
        uint32_t need = (uint32_t)(((clusters + 2) * 4 + ss - 1) / ss);
        if (need <= fat_len) break;
        fat_len = need;
    }
    if (clusters < 3) return -HXFAT_EINVAL;
    uint32_t ncl = (uint32_t)clusters;
    uint32_t bm_bytes = (ncl + 7) / 8, bm_cl = (bm_bytes + cb - 1) / cb;
    uint32_t up_bytes = (uint32_t)sizeof k_upcase, up_cl = 1;
    uint32_t bm_c = 2, up_c = bm_c + bm_cl, root_c = up_c + up_cl, used = bm_cl + up_cl + 1;
    if (used >= ncl) return -HXFAT_EINVAL;
    *clusters_out = ncl;
#define CL_LBA(c) (part + heap_off + (uint64_t)((c) - 2) * spc)

    int rc = mk_zero(m, part, 24);
    if (!rc) rc = mk_zero(m, part + fat_off, fat_len);
    if (!rc) rc = mk_zero(m, CL_LBA(bm_c), (uint64_t)used * spc);
    if (rc) return rc;

    /* FAT: media, reserved, then the three chains. */
    uint32_t entries = 2 + used, per = ss / 4;
    for (uint32_t s = 0; s * per < entries; s++) {
        uint8_t *b = mk_sector(m);
        for (uint32_t i = 0; i < per; i++) {
            uint32_t c = s * per + i, v;
            if (c >= entries) break;
            if (c == 0) v = 0xFFFFFFF8u;
            else if (c == 1) v = 0xFFFFFFFFu;
            else if (c < up_c) v = c + 1 == up_c ? 0xFFFFFFFFu : c + 1;
            else v = 0xFFFFFFFFu;
            hxfat_wr32(b + 4 * i, v);
        }
        rc = mk_write(m, part + fat_off + s, b, 1);
        if (rc) return rc;
    }

    /* Bitmap: the first `used` clusters. */
    for (uint32_t s = 0; (uint64_t)s * ss * 8 < used; s++) {
        uint8_t *b = mk_sector(m);
        for (uint32_t bit = s * ss * 8; bit < used && bit < (s + 1) * ss * 8; bit++)
            b[(bit - s * ss * 8) / 8] |= (uint8_t)(1u << (bit & 7));
        rc = mk_write(m, CL_LBA(bm_c) + s, b, 1);
        if (rc) return rc;
    }

    /* Up-case table. */
    uint8_t *b = mk_sector(m);
    uint32_t up_chk = 0;
    for (uint32_t i = 0; i < sizeof k_upcase / 2; i++) hxfat_wr16(b + 2 * i, k_upcase[i]);
    for (uint32_t i = 0; i < up_bytes; i++) up_chk = rot32(up_chk, b[i]);
    rc = mk_write(m, CL_LBA(up_c), b, 1);
    if (rc) return rc;

    /* Root: label, bitmap, up-case. */
    b = mk_sector(m);
    uint8_t *e = b;
    if (o->label) {
        size_t n = strlen(o->label);
        if (n > 11) return -HXFAT_EINVAL;
        e[0] = 0x83;
        e[1] = (uint8_t)n;
        for (size_t i = 0; i < n; i++) {
            unsigned char c = (unsigned char)o->label[i];
            if (c < 0x20 || c >= 0x7F) return -HXFAT_EINVAL;
            hxfat_wr16(e + 2 + 2 * i, c);
        }
        e += 32;
    }
    e[0] = 0x81;
    hxfat_wr32(e + 20, bm_c);
    hxfat_wr64(e + 24, bm_bytes);
    e += 32;
    e[0] = 0x82;
    hxfat_wr32(e + 4, up_chk);
    hxfat_wr32(e + 20, up_c);
    hxfat_wr64(e + 24, up_bytes);
    rc = mk_write(m, CL_LBA(root_c), b, 1);
    if (rc) return rc;

    /* Boot region: sectors 0..11, then the same again as the backup. */
    uint32_t chk = 0;
    for (uint32_t s = 0; s < 12; s++) {
        b = mk_sector(m);
        if (s == 0) {
            b[0] = 0xEB; b[1] = 0x76; b[2] = 0x90;
            memcpy(b + 3, "EXFAT   ", 8);
            hxfat_wr64(b + 64, part);
            hxfat_wr64(b + 72, vol);
            hxfat_wr32(b + 80, fat_off);
            hxfat_wr32(b + 84, fat_len);
            hxfat_wr32(b + 88, heap_off);
            hxfat_wr32(b + 92, ncl);
            hxfat_wr32(b + 96, root_c);
            hxfat_wr32(b + 100, serial);
            hxfat_wr16(b + 104, 0x0100);
            b[108] = (uint8_t)ss_shift;
            b[109] = (uint8_t)cs_shift;
            b[110] = 1;
            b[111] = 0x80;
            b[112] = (uint8_t)((uint64_t)used * 100 / ncl);
            b[510] = 0x55; b[511] = 0xAA;
        } else if (s <= 8) {
            hxfat_wr32(b + ss - 4, 0xAA550000u);
        }
        if (s < 11) {
            for (uint32_t i = 0; i < ss; i++) {
                if (s == 0 && (i == 106 || i == 107 || i == 112)) continue;
                chk = rot32(chk, b[i]);
            }
        } else {
            for (uint32_t i = 0; i < ss; i += 4) hxfat_wr32(b + i, chk);
        }
        rc = mk_write(m, part + s, b, 1);
        if (!rc) rc = mk_write(m, part + 12 + s, b, 1);
        if (rc) return rc;
    }
#undef CL_LBA
    return 0;
}

#endif /* HXFAT_EXFAT */

/* ============================================================
 *  Entry point
 * ============================================================ */

static int type_built(uint8_t t) {
    return (t == HXFAT_TYPE_FAT12 && HXFAT_FAT12) || (t == HXFAT_TYPE_FAT16 && HXFAT_FAT16) ||
           (t == HXFAT_TYPE_FAT32 && HXFAT_FAT32) || (t == HXFAT_TYPE_EXFAT && HXFAT_EXFAT);
}

static int write_mbr(Mk *m, uint64_t part, uint64_t vol, uint8_t type, uint32_t clusters) {
    uint8_t *b = mk_sector(m);
    uint8_t *e = b + 446;
    uint8_t id;
    switch (type) {
    case HXFAT_TYPE_FAT12: id = 0x01; break;
    case HXFAT_TYPE_FAT16: id = vol * m->ss < (32u << 20) ? 0x04 : 0x0E; break;
    case HXFAT_TYPE_FAT32: id = 0x0C; break;
    default:               id = 0x07; break;
    }
    (void)clusters;
    e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;    /* CHS: use the LBA fields */
    e[4] = id;
    e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
    hxfat_wr32(e + 8, (uint32_t)part);
    hxfat_wr32(e + 12, (uint32_t)vol);
    b[510] = 0x55; b[511] = 0xAA;
    return mk_write(m, 0, b, 1);
}

int hxfat_mkfs(const BlockDev *dev, const HxFatMkfsOpts *opts, void *work, size_t work_bytes) {
    static const HxFatMkfsOpts k_defaults = { 0, 0, NULL, 0, 0 };
    if (!dev || !dev->write || !work) return -HXFAT_EINVAL;
    uint32_t ss = dev->sector_size;
    if (ss < 512 || ss > 4096 || (ss & (ss - 1)) || work_bytes < ss) return -HXFAT_EINVAL;
    const HxFatMkfsOpts *o = opts ? opts : &k_defaults;
    Mk m = { dev, (uint8_t *)work, (uint32_t)(work_bytes / ss > 0xFFFF ? 0xFFFF : work_bytes / ss), ss };

    uint64_t part = 0, vol = dev->sector_count;
    if (o->partition) {
        part = dev->sector_count >= (4u << 20) / ss ? (1u << 20) / ss : 1;
        if (dev->sector_count <= part) return -HXFAT_EINVAL;
        vol = dev->sector_count - part;
        if (part + vol > 0xFFFFFFFFu) vol = 0xFFFFFFFFu - part;
    }
    uint32_t serial = o->serial ? o->serial : (uint32_t)(vol * 2654435761u) ^ 0x48584641u;

    /* Which type: the one asked for, or the first built-in fit. */
    uint8_t order[4];
    int n = 0;
    if (o->type) {
        if (!type_built(o->type)) return -HXFAT_ENOTSUP;
        order[n++] = o->type;
    } else {
        uint64_t bytes = vol * ss;
        static const uint8_t small[] = { HXFAT_TYPE_FAT12, HXFAT_TYPE_FAT16, HXFAT_TYPE_FAT32, HXFAT_TYPE_EXFAT };
        static const uint8_t mid[]   = { HXFAT_TYPE_FAT16, HXFAT_TYPE_FAT32, HXFAT_TYPE_FAT12, HXFAT_TYPE_EXFAT };
        static const uint8_t big[]   = { HXFAT_TYPE_FAT32, HXFAT_TYPE_EXFAT, HXFAT_TYPE_FAT16, HXFAT_TYPE_FAT12 };
        static const uint8_t huge[]  = { HXFAT_TYPE_EXFAT, HXFAT_TYPE_FAT32, HXFAT_TYPE_FAT16, HXFAT_TYPE_FAT12 };
        const uint8_t *pick = bytes <= (4ull << 20) ? small : bytes <= (512ull << 20) ? mid
                            : bytes <= (32ull << 30) ? big : huge;
        for (int i = 0; i < 4; i++)
            if (type_built(pick[i])) order[n++] = pick[i];
    }

    int rc = -HXFAT_EINVAL;
    for (int i = 0; i < n; i++) {
        uint8_t t = order[i];
        uint32_t clusters = 0;
        if (t == HXFAT_TYPE_EXFAT) {
#if HXFAT_EXFAT
            rc = mkfs_exfat(&m, part, vol, o, serial, &clusters);
#endif
        } else {
#if HXFAT_ANY_FAT
            FatLayout L;
            rc = fat_layout(t, ss, vol, o->cluster_bytes, &L);
            if (rc) continue;
            rc = mkfs_fat(&m, &L, part, vol, o, serial);
            clusters = L.clusters;
#endif
        }
        if (rc == -HXFAT_EINVAL && !o->type) continue;   /* doesn't fit: try the next */
        if (rc) return rc;
        if (o->partition) {
            rc = write_mbr(&m, part, vol, t, clusters);
            if (rc) return rc;
        }
        if (dev->sync) {
            rc = dev->sync(dev->ctx);
            if (rc) return rc < 0 ? rc : -HXFAT_EIO;
        }
        return 0;
    }
    return rc;
}

#endif /* HXFAT_MKFS */
