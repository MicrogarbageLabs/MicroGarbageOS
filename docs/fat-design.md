# hxFAT — FAT12/16/32 and exFAT

A native, public-domain driver for removable, PC-readable media (SD
cards, USB sticks, card images): **FAT12, FAT16 and FAT32** with long
names, and **exFAT** as a build option, including formatting. It
complements `trashfs`, which stays the format for always-resident RAM
disks; see [trashfs-format.md](trashfs-format.md). No ChaN FatFs, no
third-party code: CC0 like the rest of the tree.

API: [include/storage/hxfat.h](../include/storage/hxfat.h). Build
knobs: [include/storage/hxfat_config.h](../include/storage/hxfat_config.h).

Status: read, write, create, delete, rename, truncate and mkfs work for
all four formats, on the host and in the library for both cores of the
STM32H745. Guests reach a volume through `vm_host_fs`
(`vm_host_fs_mount_hxfat`, conventionally `/sd0`); the shell host
mounts a disk image there with `--sd=<image>` or a `type = fat` mount
in `vm.cfg`. Not yet: an SD-card `BlockDev`.

## Formats, chosen at build time

```c
/* hxfat_config.h — override with -D, as for GARBAGE_SCHED_MODE */
#define HXFAT_FAT12  1
#define HXFAT_FAT16  1
#define HXFAT_FAT32  1
#define HXFAT_EXFAT  0      /* off by default: see below */
#define HXFAT_MKFS   1      /* hxfat_mkfs */
```

A format switched off is not merely disabled: its code is not in the
binary (FAT12's 12-bit entries, FAT16's, FAT32's FSInfo, the whole of
`hxfat_exfat.c`, each format's mkfs). Mounting such a volume fails with
`-HXFAT_ENOTSUP`, not "no filesystem": the exFAT boot-sector probe is
always compiled, so a build without exFAT can say why. At least one
format must be on (`#error` otherwise).

**FAT12/16/32** are clear for any use: their long-filename patents have
expired. **exFAT** is needed for SDXC cards (64 GB and up come formatted
exFAT) and files over 4 GB. Microsoft published the specification in
2019 and Linux carries an in-kernel driver, but Microsoft still holds
exFAT patents, so it is off by default. The code is public domain like
everything else (CC0 grants no patent licence, and can't carry a
"non-commercial" condition either): it exists so the OS's own
public-domain ecosystem is self-contained. Whether to turn it on in a
product you sell is that product's patent question.

## Layers

```
 hxfat.h API: mount, open/read/write/seek/truncate, stat, mkdir,
              unlink, rename, chmod, opendir/readdir, statfs, mkfs
 ─────────────────────────────────────────────────────────────────
 hxfat.c        paths, files, directories        (format dispatch)
   hxfat_fat.c    BPB, FSInfo, 8.3 + LFN entries, short-name tails
   hxfat_exfat.c  boot region + checksum, entry sets, up-case table,
                  allocation bitmap, NoFatChain
 hxfat.c        cluster chains: walk, extend, truncate      (shared)
 hxfat.c        FAT entries (12/16/32/exFAT), sector cache  (shared)
 hxfat_mkfs.c   formatting each built-in format, optional MBR
 ─────────────────────────────────────────────────────────────────
 BlockDev       read/write/sync/sector_size/sector_count
   trashdrive (blockdev_from_trash)   image file (blockdev_file_open, host only)
   SD over SPI (to come)
```

### The block-device seam

```c
typedef struct BlockDev {
    void  *ctx;
    int  (*read)(void *ctx, uint64_t lba, void *buf, uint32_t count);   /* 0 / -errno */
    int  (*write)(void *ctx, uint64_t lba, const void *buf, uint32_t count);
    int  (*sync)(void *ctx);                    /* NULL: writes are already durable */
    uint32_t sector_size;                       /* 512 .. 4096 */
    uint64_t sector_count;
} BlockDev;
```

Same caller-supplied-vtable pattern as `VmHostTransport`. In
[include/storage/blockdev.h](../include/storage/blockdev.h).

### Finding the volume

Sector 0 is tried as a boot sector first (a "superfloppy", as
`mkfs.fat -C` makes); then as an MBR, taking the first partition of a
FAT or exFAT type; then a GPT's first Microsoft basic-data partition.

### Memory

No `malloc`. Everything lives in the caller's `HxFat`:
`HXFAT_CACHE_SECTORS` (default 4) buffers of `HXFAT_MAX_SECTOR_SIZE`
(default 512), plus about 1.3 KB of name and path scratch (a 260-unit
UTF-16 name read from disk, a 255-unit name being looked up, a
`HXFAT_PATH_MAX`-byte path). With the defaults that is about 3.8 KB,
which fits an M0+. Each open `HxFatFile` is about 100 bytes and also
the caller's. A device with sectors bigger than
`HXFAT_MAX_SECTOR_SIZE` is refused (`-HXFAT_EINVAL`).

The cache is write-back with LRU replacement. File data in whole
sectors bypasses it (straight between the caller's buffer and the
device), so large reads and writes cost no copies.

## Names

UTF-8 at the API, as everywhere else in the OS; UTF-16 on disk, with
surrogate pairs. Lookups fold case: ASCII on FAT (what every FAT
implementation agrees on), the volume's own up-case table on exFAT
(decoded for the first 128 characters at mount, walked on demand
beyond). Names given for new entries lose trailing dots and spaces, as
Windows does, and may not contain control characters or `"*/:<>?\|`.

FAT: a name that fits 8.3 with each part in one case is stored as a
short entry alone, its case kept by the NT case bits (`readme.txt`
needs no long entry). Anything else gets long-name entries plus a
generated short name: `~1` to `~4` on the basis name, then (as Windows
does) two basis characters, four hex digits of a hash of the long name
and `~1`, so a directory of hundreds of similar names doesn't rescan
itself hundreds of times per create. Lookups also match short names
(`LONGFI~1.TXT`). Bytes above ASCII in short names read as code page
437; hxFAT only writes ASCII ones.

exFAT: `hxfat_mkfs` writes the smallest legal up-case table (the
mandatory `a`–`z` mapping, the rest identity, 60 bytes compressed), so
volumes hxFAT formats fold ASCII only, like FAT. Volumes formatted by
Windows or Linux carry the full table, and hxFAT uses it.

## Power loss

Neither format has a journal, so robustness comes from **write
ordering**:

1. **Allocate before you link.** A flush writes the cache in kind
   order: FAT and bitmap sectors first, then file data, then directory
   entries. A new cluster is marked used (FAT entry or bitmap bit)
   before the entry or FAT link that points at it.
2. **Unlink before you free.** `unlink`, `rename` and shrinking
   `truncate` write the directory entry, flush, then free clusters. A
   cut in between leaks clusters (fsck reclaims them) but never leaves
   two files sharing one.
3. **Dirty flag.** The first write after mount sets it (FAT16/32: the
   clean-shutdown bit in FAT[1]; exFAT: `VolumeDirty`), and flushes;
   `hxfat_unmount` clears it. A volume that was already dirty at mount
   is left dirty (for fsck to see); `HxFat.was_dirty` says so.
4. **Hints only.** FSInfo's free count is trusted only on a clean
   volume; exFAT's percent-in-use is written at unmount. Otherwise the
   free count is recounted on first need (`hxfat_statfs`).
5. File sizes reach the disk on `hxfat_close`, `hxfat_fsync`,
   `hxfat_sync` and `hxfat_unmount`.

exFAT files and directories are kept contiguous (`NoFatChain`) while
they can grow in place; when the next cluster is taken, the run is
rewritten as an ordinary FAT chain first. `ValidDataLength` is honoured
when reading, and growing a file by `truncate` reserves clusters
without zeroing them.

## Scope

| | FAT12/16/32 | exFAT |
|---|---|---|
| Read, write, create, delete, rename, truncate | yes | yes |
| Long names | LFN, UTF-16 ↔ UTF-8 | native, up-case table |
| Files > 4 GB | no (format limit; `-HXFAT_EFBIG`) | yes |
| mkfs | yes, optional MBR | yes, optional MBR |
| Sector sizes | 512 – 4096 | 512 – 4096 |
| Not done | TexFAT writes (a two-FAT exFAT volume mounts read-only), access-control entries, timestamps' 10 ms / UTC-offset fields, defragmentation, fsck |

One caller at a time per volume: hxFAT takes no locks. Two handles may
read one file; a file open for writing can't be opened again, renamed
or removed (`-HXFAT_EBUSY`).

## Testing (hxci)

- **`src/storage/tests/test_hxfat.c`** runs every scenario once per
  built-in format on a RAM disk formatted by `hxfat_mkfs`: round trips,
  long and non-ASCII names, short-name tails, multi-megabyte files
  written in odd chunks, directories growing past a cluster and a
  FAT12/16 root filling up, rename and replace, seeks past the end,
  truncate both ways, filling the disk and freeing it again, read-only
  mounts, the dirty flag, 512/1024/4096-byte sectors with an MBR, and
  a random workload checked against an in-memory model.
- **Power cut:** a RAM disk that drops every write after the Nth runs a
  workload for N across its whole length. After each cut the volume
  must mount, every file must read to its end, and no cluster may
  belong to two files.
- **`test_hxfat_compat.c`** checks against independent implementations,
  skipping when the tools are missing (CI installs dosfstools, mtools
  and exfatprogs): images hxFAT formats and writes must pass
  `fsck.fat -n -V` / `fsck.exfat -n` and read back byte for byte
  through mtools; images `mkfs.fat` and mtools make must read back
  through hxFAT, which then writes on them and fsck checks again;
  volumes `mkfs.exfat` formats (default, 4 KB clusters, packed bitmap)
  take hxFAT's writes and pass `fsck.exfat`.
- **Both builds:** the `linux` and `windows` targets run the tests with
  exFAT off (so mounting or formatting exFAT must say `ENOTSUP`);
  `linux-exfat` and `windows-exfat` build with `HXFAT_EXFAT=1` and
  `HXFAT_MAX_SECTOR_SIZE=4096` and run them all.

## Guests: /sd0

`vm_host_fs_mount_hxfat(name, fs)` ([vm_host_fs.h](../include/vm/vm_host_fs.h))
puts a volume the host has mounted into the guests' namespace, beside
`/td0` (trashfs) and `/host`. The file syscalls map one to one: open
flags and error numbers are Linux's on both sides, `unlinkat` keeps
POSIX's split (`-EISDIR` without `AT_REMOVEDIR`, `-ENOTDIR` with it on
a file), `SYS_RENAMEAT` (38) renames and moves in place, files and
directories, and `run /sd0/x.elf` loads from it. A rename across mounts
says `-EXDEV`, as on Linux; the shell's `mv` then copies. A volume mounted
`HXFAT_MOUNT_RDONLY` gives `-EROFS` to every write. Unmounting the entry
closes the guests' fds on it first, so the sizes they hold reach the
volume. Two limits come from the guest ABI rather than hxFAT: `readdir`'s
`VmDirent` holds 63 bytes of name (longer names are cut at a UTF-8
character boundary), and `lseek` and sizes are 32-bit.

In the 05_shell host, `--sd=<image>` mounts a disk image as `/sd0`,
creating and formatting it (64 MB, one partition) if it's missing; in
`vm.cfg`, `[mount.<name>]` with `type = fat`, `path=`, `size_mb=` and
`writable=` does the same for any name. The host stamps files with its
local time and unmounts cleanly on exit.
`src/vm/tests/test_vm_host_fs_hxfat.c` drives the syscalls against a
RAM-disk `/sd0`.

## Next

1. An SD card `BlockDev` over SPI, once the bus seam exists.
2. A read-only build knob for bootloaders, and an fsck.
3. Rename on trashfs, so `SYS_RENAMEAT` works on `/td0` too (it says
   `-ENOSYS` there today, and the shell's `mv` copies instead).
