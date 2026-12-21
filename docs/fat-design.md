# FAT32 and exFAT — design note (draft)

A native, public-domain driver for removable, PC-readable media (SD
cards, USB sticks): **FAT32** always, **exFAT** as a build option. It
complements `trashfs`, which stays the format for always-resident RAM
disks; see [trashfs-format.md](trashfs-format.md). No ChaN FatFs, no
third-party code: CC0 like the rest of the tree.

Status: **design, not yet implemented.**

## Why two formats, and the build switch

- **FAT32** (with FAT12/16 read support for small cards) ships in every
  build. Its long-filename patents have expired, so it is clear for
  commercial use.
- **exFAT** is needed for SDXC cards (64 GB and up come formatted
  exFAT) and files over 4 GB. Microsoft published the specification in
  2019, but its patents are held to run until about 2029, so exFAT is
  **compiled out** of commercial builds until a licence or expiry:

```c
/* config.h */
#ifndef GARBAGE_FS_EXFAT
#define GARBAGE_FS_EXFAT 0      /* 1: build the exFAT code */
#endif
```

  With `GARBAGE_FS_EXFAT=0` no exFAT code is in the binary: not merely
  disabled. Mounting an exFAT volume then fails with `-ENOTSUP`. (Check
  the expiry date against the actual patent numbers before relying on
  it.)

## Layers

```
 vm_host_fs mounts (/sd0)        ← unchanged syscall layer: openat, read, write, readdir…
 ─────────────────────────────
 fat_vol.c    mount, open files, paths, directories   (format dispatch)
   fat32_dir.c   8.3 + LFN entries      exfat_dir.c  entry sets, up-case, checksums
   fat32_alloc.c FAT + FSInfo           exfat_alloc.c allocation bitmap, NoFatChain
 fat_chain.c  cluster ↔ sector, chain walk and extend  (shared)
 fat_cache.c  sector cache, write-back, ordering       (shared)
 ─────────────────────────────
 BlockDev     read/write/sync/sector_size/count        (new seam)
   trashdrive (RAM)   image file (host tests)   SD over SPI (the board)
```

### The block-device seam (new)

`trashdrive` today is a concrete RAM device. FAT needs the same calls
behind a vtable, so one driver runs on a RAM disk, an image file on the
host, and an SD card:

```c
typedef struct BlockDev {
    void  *ctx;
    int  (*read)(void *ctx, uint64_t lba, void *buf, uint32_t count);   /* 0 / -errno */
    int  (*write)(void *ctx, uint64_t lba, const void *buf, uint32_t count);
    int  (*sync)(void *ctx);                    /* everything written is durable */
    uint32_t sector_size;                       /* 512 or 4096 */
    uint64_t sector_count;
} BlockDev;
```

Backends: `trashdrive` (wrap it), `blockdev_file` (host only: an image
file, for tests and for poking at real card images), and later the SD
card over the SPI bus seam. Same caller-supplied-vtable pattern as
`VmHostTransport` and `SlabLocker`.

### Memory

No `malloc`. `fat_mount` takes a caller region for the sector cache and
the open-file table, like `slab_init` and `trash_init`; their sizes are
build knobs (`FAT_CACHE_SECTORS`, default 4; `FAT_MAX_OPEN`, default 8).
A 4-sector cache is about 2 KB, which fits an M0+.

## Scope

| | FAT32 | exFAT |
|---|---|---|
| Read | v1 (FAT12/16 too) | v3 |
| Write, create, delete, rename | v2 | v4 |
| Long names | LFN, UTF-16 ↔ UTF-8 | native UTF-16 ↔ UTF-8, up-case table |
| Files > 4 GB | no (format limit) | yes |
| mkfs | v2 (for tests and the shell) | v4 |
| Not planned | TexFAT, access-control entries, FAT32 > 2 TB, defragmentation |

Names are UTF-8 at the API, as everywhere else in the OS. Case-folding
for lookups is ASCII-only on FAT32, and uses the volume's own up-case
table on exFAT.

## Power loss

Neither format has a journal, so robustness comes from **write
ordering**, enforced by `fat_cache.c`:

1. Allocate before you link: mark clusters used (FAT entry or bitmap)
   and sync, then write the data, then the directory entry that points
   at it.
2. Freeing goes the other way: remove the directory entry, sync, then
   free the clusters. A cut in between leaks clusters (fsck reclaims
   them) but never cross-links two files.
3. Set the dirty flag on the first write after mount (FAT32: bit in
   FAT[1]; exFAT: `VolumeFlags.VolumeDirty`), clear it on clean
   unmount or sync. A volume mounted dirty is still usable; the shell
   says so.
4. FSInfo's free count and exFAT's percent-in-use are hints only:
   recomputed when the volume was dirty.

## Testing (hxci)

- **Images:** `mkfs.fat -F 32` and `mkfs.exfat` make fixtures at test
  time (skipped with `hxtests_skip` when the tools are missing), read
  through `blockdev_file`.
- **Round trip:** write with this driver, then check with
  `fsck.fat -n` and `fsck.exfat -n`; write with Linux tools (mtools,
  or a loop mount where CI allows), read with this driver.
- **Power cut:** a `BlockDev` wrapper that drops every write after the
  Nth, run for every N over a scripted workload. After each cut, mount
  plus fsck must find no cross-linked or corrupt files (leaks allowed).
- **Both builds:** a `GARBAGE_FS_EXFAT=1` target alongside the default,
  like `linux-presched`, so CI proves the exFAT-off build has no exFAT
  symbols (`nm` check) and still rejects exFAT volumes cleanly.

## Order of work

1. `BlockDev` seam, `trashdrive` and `blockdev_file` backends.
2. Shared cache and cluster-chain layers.
3. FAT32 read, mounted as `/sd0` through `vm_host_fs`.
4. FAT32 write, mkfs, power-cut tests.
5. exFAT read, then write (behind `GARBAGE_FS_EXFAT`).
6. SD card over SPI, once the bus seam exists.
