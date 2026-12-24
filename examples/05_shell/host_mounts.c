/* ============================================================
 *  host_mounts.c — mount-table installer.
 *
 *  See host_mounts.h for the contract.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "host_mounts.h"

#include "host_util.h"
#include "vm/vm_host_fs.h"
#include "storage/blockdev.h"
#include "storage/hxfat.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

/* ---- FAT/exFAT disk images (hxFAT) --------------------------
 *
 * Each image mount keeps its file, BlockDev and HxFat here for the
 * life of the host; host_mounts_shutdown unmounts them cleanly (the
 * volume's dirty flag clears only then). */

#define FAT_MOUNT_MAX 4

static struct {
    bool         used;
    char         name[16];
    BlockDevFile file;
    BlockDev     dev;
    HxFat        fs;
} g_fat[FAT_MOUNT_MAX];

/* hxFAT's clock: the host's local wall time (FAT stores local time),
 * as seconds since 1970 counted on the local calendar. */
static int64_t fat_clock(void *ctx) {
    (void)ctx;
    time_t now = time(NULL);
    struct tm *lt = localtime(&now);
    if (!lt) return (int64_t)now;
    int64_t y = lt->tm_year + 1900, m = lt->tm_mon + 1, d = lt->tm_mday;
    y -= m <= 2;                                   /* days from 1970-01-01 */
    int64_t era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return days * 86400 + lt->tm_hour * 3600 + lt->tm_min * 60 + lt->tm_sec;
}

static const char *fat_type_name(int t) {
    switch (t) {
    case HXFAT_TYPE_FAT12: return "FAT12";
    case HXFAT_TYPE_FAT16: return "FAT16";
    case HXFAT_TYPE_FAT32: return "FAT32";
    case HXFAT_TYPE_EXFAT: return "exFAT";
    default:               return "?";
    }
}

/* Mount the image at `path` as /<name>, first creating and
 * formatting it at size_mb when it doesn't exist. */
static bool mount_fat_image(const char *name, const char *path, bool writable, uint32_t size_mb) {
    int slot = -1;
    for (int i = 0; i < FAT_MOUNT_MAX; i++)
        if (!g_fat[i].used) { slot = i; break; }
    if (slot < 0) {
        fprintf(stderr, "host: /%s: at most %d disk images\n", name, FAT_MOUNT_MAX);
        return false;
    }
    struct stat st;
    bool fresh = stat(path, &st) != 0;
    if (fresh && !writable) {
        fprintf(stderr, "host: /%s: no image at '%s' (and the mount is read-only)\n", name, path);
        return false;
    }
    int rc = blockdev_file_open(&g_fat[slot].dev, &g_fat[slot].file, path, 512,
                                fresh ? (uint64_t)(size_mb ? size_mb : 64) << 20 : 0);
    if (rc) {
        fprintf(stderr, "host: /%s: cannot open '%s' (%d)\n", name, path, rc);
        return false;
    }
    if (fresh) {
        /* A card-shaped image: one partition at 1 MiB, the type
         * hxfat_mkfs picks for the size, labelled after the mount. */
        static uint8_t work[64 * 1024];
        char label[12];
        size_t n = strlen(name);
        if (n > 11) n = 11;
        for (size_t i = 0; i < n; i++) {
            char c = name[i];
            label[i] = (char)((c >= 'a' && c <= 'z') ? c - 32 : (c == '-' ? '_' : c));
        }
        label[n] = 0;
        HxFatMkfsOpts o = { 0, 0, label, 0, 1 };
        rc = hxfat_mkfs(&g_fat[slot].dev, &o, work, sizeof work);
        if (rc) {
            fprintf(stderr, "host: /%s: formatting '%s' failed (%d)\n", name, path, rc);
            blockdev_file_close(&g_fat[slot].file);
            return false;
        }
    }
    rc = hxfat_mount(&g_fat[slot].fs, &g_fat[slot].dev, writable ? 0 : HXFAT_MOUNT_RDONLY);
    if (rc) {
        if (rc == -HXFAT_ENOTSUP)
            fprintf(stderr, "host: /%s: '%s' is a format this build leaves out "
                    "(exFAT needs HXFAT_EXFAT=1)\n", name, path);
        else
            fprintf(stderr, "host: /%s: no FAT or exFAT volume in '%s' (%d)\n", name, path, rc);
        blockdev_file_close(&g_fat[slot].file);
        return false;
    }
    hxfat_set_clock(&g_fat[slot].fs, fat_clock, NULL);
    if (!vm_host_fs_mount_hxfat(name, &g_fat[slot].fs)) {
        fprintf(stderr, "host: vm_host_fs_mount_hxfat('%s') failed\n", name);
        hxfat_unmount(&g_fat[slot].fs);
        blockdev_file_close(&g_fat[slot].file);
        return false;
    }
    g_fat[slot].used = true;
    snprintf(g_fat[slot].name, sizeof g_fat[slot].name, "%s", name);
    fprintf(stderr, "host: /%s mounted from '%s' (%s%s, %s)%s\n", name, path,
            fat_type_name(hxfat_type(&g_fat[slot].fs)), g_fat[slot].fs.part_lba ? ", partitioned" : "",
            g_fat[slot].fs.rdonly ? "read-only" : "read/write",
            g_fat[slot].fs.was_dirty ? " - it wasn't unmounted cleanly last time" : "");
    if (fresh) fprintf(stderr, "host: /%s: created and formatted a new %u MB image\n",
                       name, (unsigned)(size_mb ? size_mb : 64));
    return true;
}

void host_mounts_shutdown(void) {
    for (int i = 0; i < FAT_MOUNT_MAX; i++) {
        if (!g_fat[i].used) continue;
        vm_host_fs_unmount(g_fat[i].name);      /* closes guests' open files on it */
        int rc = hxfat_unmount(&g_fat[i].fs);
        if (rc) fprintf(stderr, "host: /%s: unmount failed (%d)\n", g_fat[i].name, rc);
        blockdev_file_close(&g_fat[i].file);
        g_fat[i].used = false;
    }
}

/* Install the default mount pair: /td0 (trashfs) + /host (passthrough).
 * Returns false only on /td0 failure (the /host mount degrades to
 * "skipped" with a logged warning). */
static bool install_defaults(TrashfsVolume *trash_vol,
                             const char    *host_fs_root,
                             bool           host_fs_writable,
                             bool           host_fs_disabled) {
    if (!vm_host_fs_mount_trashfs("td0", trash_vol)) {
        fprintf(stderr, "host: vm_host_fs_mount_trashfs('td0') failed\n");
        return false;
    }
    if (host_fs_disabled) return true;

    struct stat st;
    if (stat(host_fs_root, &st) != 0) {
        if (host_mkdir(host_fs_root, 0755) != 0) {
            fprintf(stderr, "host: warning - could not create '%s' for "
                    "/host mount: %s\n",
                    host_fs_root, strerror(errno));
            fprintf(stderr, "host: /host will be disabled\n");
            return true;
        }
    }
    if (!vm_host_fs_mount_host("host", host_fs_root, host_fs_writable)) {
        fprintf(stderr, "host: warning - vm_host_fs_mount_host('%s') failed\n",
                host_fs_root);
        fprintf(stderr, "host: /host will be disabled\n");
        return true;
    }
    fprintf(stderr, "host: /host mounted from '%s' (%s)\n",
            host_fs_root, host_fs_writable ? "read/write" : "read-only");
    return true;
}

/* Install one config-driven mount. Returns false on a hard failure
 * (trashfs install fails, or a HOST mount has no path). The "multiple
 * writable mounts" case warns and skips (returns true). */
static bool install_one(const HostMount *m,
                        TrashfsVolume   *trash_vol,
                        uint32_t         trash_region_kb,
                        bool            *any_td_mounted_inout) {
    if (m->kind == HOST_MOUNT_TMPFS || m->kind == HOST_MOUNT_SD) {
        /* tmpfs and sd both map to the single trashfs RAM disk today.
         * On hardware they'll diverge (tmpfs stays in RAM; sd uses
         * the SD card driver). For now: enforce one writable volume
         * until multi-volume support. */
        if (*any_td_mounted_inout) {
            fprintf(stderr, "host: vm.cfg: multiple writable mounts "
                    "(tmpfs/sd) not supported yet (ignoring mount.%s)\n",
                    m->name);
            return true;
        }
        if (!vm_host_fs_mount_trashfs(m->name, trash_vol)) {
            fprintf(stderr, "host: vm_host_fs_mount_trashfs('%s') failed\n",
                    m->name);
            return false;
        }
        const char *kind_str =
            (m->kind == HOST_MOUNT_TMPFS) ? "tmpfs" : "sd";
        fprintf(stderr, "host: /%s mounted (%s via trashfs, %u KB%s)\n",
                m->name, kind_str, (unsigned)trash_region_kb,
                m->size_kb ? "; size_kb override ignored" : "");
        *any_td_mounted_inout = true;
        return true;
    }

    if (m->kind == HOST_MOUNT_FAT) {
        if (m->path[0] == '\0') {
            fprintf(stderr, "host: vm.cfg: [mount.%s] type=fat needs a "
                    "'path' to a disk image\n", m->name);
            return false;
        }
        return mount_fat_image(m->name, m->path, m->writable_set ? m->writable : true, m->size_mb);
    }

    /* HOST passthrough. Path is required. */
    if (m->path[0] == '\0') {
        fprintf(stderr, "host: vm.cfg: [mount.%s] type=host needs a "
                "'path' setting\n", m->name);
        return false;
    }
    struct stat st;
    if (stat(m->path, &st) != 0) {
        if (host_mkdir(m->path, 0755) != 0) {
            fprintf(stderr, "host: vm.cfg: [mount.%s] cannot create '%s': "
                    "%s\n", m->name, m->path, strerror(errno));
            return false;
        }
    }
    if (!vm_host_fs_mount_host(m->name, m->path, m->writable)) {
        fprintf(stderr, "host: vm.cfg: [mount.%s] "
                "vm_host_fs_mount_host('%s') failed\n",
                m->name, m->path);
        return false;
    }
    fprintf(stderr, "host: /%s mounted from '%s' (%s)\n",
            m->name, m->path, m->writable ? "read/write" : "read-only");
    return true;
}

bool host_mounts_install(const HostConfig *hc,
                         TrashfsVolume   *trash_vol,
                         uint32_t         trash_region_kb,
                         const char      *host_fs_root,
                         bool             host_fs_root_explicit,
                         bool             host_fs_writable,
                         bool             host_fs_disabled,
                         const char      *sd_image) {
    /* --sd=<image> is /sd0, whatever else is mounted; it replaces a
     * vm.cfg [mount.sd0]. */
    if (hc->mount_count == 0) {
        if (!install_defaults(trash_vol, host_fs_root,
                              host_fs_writable, host_fs_disabled))
            return false;
        return !sd_image || mount_fat_image("sd0", sd_image, true, 0);
    }

    bool any_td_mounted = false;
    for (unsigned i = 0; i < hc->mount_count; i++) {
        /* The command line's /host knobs (--host-fs=, --host-fs-rw,
         * --no-host-fs) win over vm.cfg's [mount.host]. */
        HostMount m = hc->mounts[i];
        if (sd_image && strcmp(m.name, "sd0") == 0) continue;
        if (m.kind == HOST_MOUNT_HOST && strcmp(m.name, "host") == 0) {
            if (host_fs_disabled) continue;
            if (host_fs_root_explicit)
                snprintf(m.path, sizeof m.path, "%s", host_fs_root);
            if (host_fs_writable) m.writable = true;
        }
        if (!install_one(&m, trash_vol, trash_region_kb,
                         &any_td_mounted)) {
            return false;
        }
    }
    return !sd_image || mount_fat_image("sd0", sd_image, true, 0);
}
