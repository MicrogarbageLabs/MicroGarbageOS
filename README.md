# Microgarbage OS
## Powered by AI slop and shamelessness

[![test](https://github.com/MicrogarbageLabs/MicrogarbageOS/actions/workflows/test.yml/badge.svg)](https://github.com/MicrogarbageLabs/MicrogarbageOS/actions/workflows/test.yml)
[![build](https://github.com/MicrogarbageLabs/MicrogarbageOS/actions/workflows/build.yml/badge.svg)](https://github.com/MicrogarbageLabs/MicrogarbageOS/actions/workflows/build.yml)

Microgarbage OS is a small real-time operating system for
microcontrollers. It brings desktop-class ideas — loadable, sandboxed
applications, a read/write filesystem, an interactive shell, message
passing between tasks, live multi-channel audio — down to M0/M3/M4-class
parts with no MMU, and keeps everything machine-specific behind a thin
hardware-abstraction layer.

Applications are **off-the-shelf RISC-V binaries**: ordinary RV32IMC
(or RV32IMFDC, with hardware floating point) ELFs built with a stock `riscv32-unknown-elf-gcc` or clang, loaded and
sandboxed at run time by the kernel's virtual machine. The application
ABI is fixed, so the same app binary runs on every board the HAL has
been brought up on, and on Linux and Windows, where the OS runs as an
ordinary program for development.

Public domain (CC0), no warranty — and CC0 all the way down in the OS
itself: no third-party or vendored code in the kernel, the VM or the
libraries, not even the filesystems (`trashfs` and the FAT/exFAT
driver `hxFAT` are native public-domain implementations). Two things
in the examples aren't: EEMBC's CoreMark benchmark
(`examples/05_shell/host_files_src/bench/coremark/`, Apache 2.0 and
EEMBC's terms for its name), and the guest math library's exp, log,
sin, cos and atan (`examples/common/guest/mg_math.c`), which follow
fdlibm and keep Sun's permissive notice.

## The kernel

- **Tasks are sandboxed apps.** Each application is an RV32IMFDC VM with
  its own code, read-only data and private data regions, plus a shared
  region the kernel manages. Up to 64 run at once. A bad pointer traps
  in the app, not in the kernel, and unloading an app frees whatever it
  still held.
- **Two schedulers, one API.** The default is cooperative round-robin
  with an adaptive quantum and critical sections that are paid back
  later instead of starving others. Build with `GARBAGE_SCHED_MODE=1`
  for the preemptive scheduler: a systick time-slices tasks, round-robin
  or strict priority, and each app runs as a preemptible task. Apps
  don't change between the two.
- **Time.** A global tick, sleeping for N ticks or until a deadline,
  and periodic tasks (`SYS_SET_RELOAD_PERIOD` and
  `SYS_YIELD_UNTIL_RELOAD`) that wake on a fixed period and catch up
  without drifting when they overrun.
- **Message passing.** Every task has a bounded mailbox with a sender
  whitelist (`SYS_SEND`, `SYS_RECV`, blocking or with a timeout). Kernel
  services sit behind **service channels**: lock-free request/response
  rings that work between threads or between cores, so a service can
  live on the other core of a dual-core part.
- **Memory.** No `malloc` required anywhere. The caller hands the
  kernel its regions; a two-layer slab allocator and bump allocators
  carve them up, and apps get `SYS_ALLOC` from the shared region.
- **Files.** POSIX-shaped syscalls (`openat`, `read`, `write`, `lseek`,
  `mkdirat`, `unlinkat`, `readdir`) with Linux's RISC-V numbers, so
  newlib or picolibc wrappers work as-is. Mount points choose the
  backend: a `trashfs` RAM disk (`/td0`), a host directory (`/host`),
  or a PC-formatted card or disk image (`/sd0`). That last is
  **hxFAT**: FAT12/16/32 with long names, and exFAT as a build
  option, formatting included, on any `BlockDev` (RAM disk, image
  file, SD card). Which formats are in is a
  build-time choice ([include/storage/hxfat_config.h](include/storage/hxfat_config.h),
  [docs/fat-design.md](docs/fat-design.md)).
- **Console.** Pluggable transports (stdio, a pty, TCP), one shell
  session per transport, raw terminal input and a tile-based text UI
  for full-screen apps.
- **Audio.** A mixer, music player, sample pool and voice arbiter run
  as a service behind a channel; apps load sounds, trigger effects and
  stream music through syscalls.
- **The HAL.** `include/vm/host_platform.h` is the whole platform seam:
  a monotonic clock, sleep, and a stop request. `src/host/` has POSIX
  and Win32 versions, and `platform_stub.c` is the template for a new
  target. The preemptive scheduler's port contract (systick, context
  switch, idle, critical sections) is in
  [docs/scheduler-mcu-port.md](docs/scheduler-mcu-port.md).

Syscalls come in two ranges: Linux-compatible numbers (`SYS_READ` = 63,
`SYS_WRITE` = 64, `SYS_EXIT` = 93, ...) and the kernel's own from 1024
(`SYS_YIELD`, `SYS_SEND`, `SYS_ALLOC`, fixed-point math, `memcpy`
acceleration, audio, ...). The full table is
[include/vm/vm_ecall.h](include/vm/vm_ecall.h).

## Status

| | |
|---|---|
| Linux, Windows | Run the OS as a program (the shell host). Every unit test passes on both. |
| Microcontrollers | The kernel is portable C11 with no OS calls outside the HAL. The first board, the Nucleo-H745ZI-Q, is in progress: the library builds for both its cores, and the M7 runs a first program ([boards/nucleo-h745](boards/nucleo-h745/README.md)). The scheduler's hooks for it are specified, not yet wired. |

## Quick start

Download a package from
[Releases](https://github.com/MicrogarbageLabs/MicrogarbageOS/releases):
a numbered release, or `nightly`, built from the latest commit that
passed the tests. Each holds the shell host, the shell itself
(`shell.elf`), the kernel as a static library with its headers, and the
docs.

```sh
tar xzf microgarbage-linux-x86_64.tar.gz
cd microgarbage-linux-x86_64
./host shell.elf          # Windows: host.exe shell.elf
```

`help` lists the shell's commands. The shell runs other apps from the
filesystem; `vm.cfg.example` shows the host's settings (memory sizes,
mounts, transports).

To write apps, or hosts of your own, take the dev kit,
`microgarbage-devkit.tar.gz`, from the same release: the library for
Linux and Windows with its headers, the guest runtime and linker
script, a template for an app, and the examples, each an hxide
project. It has none of the OS's source and needs only hxide's release,
which has clang, lld and MinGW-w64 with it; its
[README](docs/devkit.md) says how.

## Building

The OS builds with [hxide](https://github.com/MicrogarbageLabs/hxide),
from `microgarbage.hxproj`, on Linux, for Linux and for Windows (with
MinGW-w64). hxide's release has clang, lld and MinGW-w64 with it, and
nothing else needs installing; `ci/get-hxide.sh DIR` fetches the one CI
uses. [hxci](https://github.com/MicrogarbageLabs/hxci) is a
sibling checkout for the tests' `hxtests.h`:

```sh
ls ..                                 # MicrogarbageOS  hxci  (hxide)
hxide build                           # the default target: linux, debug
hxide build release --all-targets     # everything below, release
hxide test --all-targets              # every suite; Windows ones under wine
ci/build.sh dist                      # dist/packages/: the Linux and Windows packages, and the dev kit
```

`ci/build.sh dist` builds the library in release, then every example
(the packages take the shell host and `shell.elf` from
`examples/05_shell`), then runs `hxide dist` and puts the dev kit
together.

Or open the project in the hxide window and pick a target there.

| Target | What it builds |
|---|---|
| `linux` | `libmicrogarbage.a` and most of the test programs |
| `linux-presched` | the kernel with the preemptive scheduler, and its tests |
| `linux-audio-small` | a tiny audio pool and arbiter, so their tests reach the limits |
| `linux-exfat` | hxFAT with exFAT and 4 KB sectors compiled in, and its tests |
| `linux-fpu-soft` | the F and D instruction tests with no host FPU and no decode cache: the software IEEE 754 engine alone |
| `windows`, `windows-presched`, `windows-audio-small`, `windows-exfat` | the same for Windows |
| `cm7`, `cm4` | the library for the STM32H745's two cores, with hxide's clang and Cortex-M newlib (no tests: they run on the host) |

Configs are `debug` (the default), `release` and `san` (address and
undefined-behaviour sanitizers).

Each example is an hxide project of its own, its hosts and its RISC-V
guests (clang and lld cross-compile them; no RISC-V gcc needed): see
[examples/README.md](examples/README.md). The OS itself, the shell host
and `shell.elf`, is `examples/05_shell`. The VM's tests load the guests
of 01_hello, 02_counter and 04_keydump from those examples' `dist/`, and
skip when they aren't built. `ci/build.sh examples` builds the library
in release and then every example and board; `ci/build.sh dist` makes
the release packages and the dev kit, as CI does.

Boards are hxide projects of their own too, under `boards/`: so far the
Nucleo-H745ZI-Q ([boards/nucleo-h745](boards/nucleo-h745/README.md)),
which also says how to flash it.

## Tests

There's a test program per file under `src/*/tests/`, written with
hxci's `hxtests.h`: each test runs in its own process with a timeout,
so a crash or a hang fails only that test.

```sh
hxide test -t linux                   # build and run one target's tests
hxide test san -t linux               # the same under the address and UB sanitizers
hxci run                              # every sanitized Linux test program, in parallel (hxci.toml)
hxci run vm_sched/                    # one suite; or a test, or a pattern
```

hxci runs the test programs `hxide` built: the Linux
ones in the `san` config by `hxci.toml` (build them first with
`hxide test san` for each Linux target), the Windows ones on Windows by
`hxci --config hxci-windows.toml run`. Tests that load app ELFs
(`vm_real_elf`, `vm_host_stdio`, `vm_host_fs`) skip themselves until
their examples are built (`ci/build.sh examples`).

## CI, releases and nightlies

- **[test.yml](.github/workflows/test.yml)**, on every push and pull
  request: builds hxide from source, then every example with it, runs
  the Linux tests under the address and undefined-behaviour sanitizers
  (`hxide test san`), cross-builds the Windows test programs, and runs
  those with hxci on a Windows machine. JUnit files and hxci's run
  folders are kept when something fails.
- **[build.yml](.github/workflows/build.yml)**: a tag `v*` publishes a
  release; every night at 06:00 UTC, if anything changed, the
  `nightly` pre-release is replaced. Both run the tests first and
  publish nothing unless they pass, then attach
  `microgarbage-linux-x86_64.tar.gz`,
  `microgarbage-windows-x86_64.zip` and the dev kit,
  `microgarbage-devkit.tar.gz` (`ci/build.sh devkit`).

## Layout

```
MicrogarbageOS/
├── microgarbage.hxproj     ← hxide project: targets, configs, packages
├── hxci.toml               ← hxci: the Linux test programs
├── hxci-windows.toml       ← hxci: the Windows test programs
├── ci/build.sh             ← CI's builds with hxide: the examples, boards, packages, dev kit
├── include/                ← every public header
│   ├── vm/                 ← the kernel: VM, loader, syscalls, scheduler, mailboxes, services
│   ├── containers/ memory/ storage/ audio/ math/ util/ ik/
│   └── containers.h math.h audio.h storage.h memory.h   ← aggregators
├── src/
│   ├── vm/                 ← the kernel, and the host bridges (stdio, fs, tui, audio)
│   ├── host/               ← the HAL: POSIX, Win32, and the stub for new targets
│   ├── containers/ memory/ storage/ audio/ math/ util/ ik/
│   └── */tests/            ← the unit tests (hxci)
├── boards/nucleo-h745/     ← the first board: an STM32H745 (Cortex-M7 and M4)
├── examples/
│   ├── 01_hello … 08_rtos_demo   ← embedding the kernel, step by step
│   ├── 05_shell/           ← the shell host and the shell (the OS as a program)
│   └── common/             ← the app SDK (vm_runtime, tui, audio, fs) and linker script
└── docs/                   ← design notes: scheduler, IPC, transports, trashfs, audio
```

## Writing apps

An app is a freestanding RV32IMC C program linked with
`examples/common/guest.ld`, or RV32IMFDC (`-march=rv32imfdc
-mabi=ilp32d`) to use the VM's floating point. `examples/common/guest/`
is the SDK: `vm_runtime.h` (syscalls), `fs.h`, `tui.h`, `audio.h`, a
small libc (`stdio.h`, `stdlib.h`, `string.h`, `time.h`), and for
hard-float apps a math library (`math.h`, `mg_math.c`).
`examples/common/guest_template/` is a starting point (the dev kit's
`guest-sdk/`), and `examples/05_shell/host_files_src/` has a dozen small
apps (snake, a music player, a file-system demo). They're hxide
projects, cross-compiled by clang and linked by lld. Copy the result
into the host's `host_files/` and run it from the shell.

## Kernel building blocks

The OS is assembled from small, independent, caller-owns-the-memory C
modules: the VM and its services, data structures, fixed-point math,
the audio engine, storage and allocators. Each also stands alone if you
want to lift one into another project:

1. Add `include/` to your include path.
2. Include what you need, either an aggregator or one module:

```c
#include "containers.h"            /* all data structures */
#include "containers/ring_buffer.h" /* or just one */
```

3. Build the `.c` files of the modules you use, and of what they
   depend on:

| Module        | Depends on (compile-time)            |
|---------------|--------------------------------------|
| hashtable     | (none)                               |
| avlhash       | avl_core                             |
| ring_buffer   | (none)                               |
| fifo_queue    | ring_buffer                          |
| stack         | (none)                               |
| slist         | (none)                               |
| dlist         | (none)                               |
| tree          | avl_core                             |
| fixed_point   | (none)                               |
| fast_div      | bits                                 |
| bits          | (none, header-only)                  |
| audio_mixer   | ring_buffer, fixed_point             |
| music_player  | audio_mixer (and its deps)           |
| audio_pool    | (none)                               |
| audio_pool_stream | audio_pool, music_player         |
| audio_arbiter | audio_pool                           |
| audio_fft     | (none — fixed-point, no libm)        |
| audio_sink    | (none — WAV dump; waveout needs -lwinmm) |
| audio_service | audio_mixer, audio_pool, audio_arbiter, music_player, service_channel |
| trashdrive    | (none)                               |
| trashfs       | (none)                               |
| bump          | slab_stack (only if using slab path) |
| slab_stack    | (none)                               |
| service_channel | spsc_ring                          |
| channel_thread | service_channel (POSIX/Cygwin: pthreads) |
| channel_win32 | service_channel (native Windows)     |
| vm_core       | (none)                               |
| vm_loader     | vm_core, bump                        |
| vm_ecall      | vm_core                              |
| vm_mailbox    | fifo_queue, ring_buffer              |
| vm_sched      | vm_core, vm_ecall                    |
| vm_system     | all of the above + slab_stack        |
| vm_host_stdio | vm_system (optional host bridge)     |
| vm_host_fs    | vm_system, vm_host_stdio, trashfs    |
| vm_host_audio | vm_system, audio_service, service_channel |

So for example, to use `music_player`, copy and build:
`music_player.c`, `audio_mixer.c`, `ring_buffer.c`, and the
corresponding headers in `include/`.

### containers

#### hashtable

String-keyed hashtable with auto-resize and chained collisions.
Pluggable allocator (defaults to malloc/free); the `_create_with_allocator`
variant accepts custom alloc/free function pointers.

FNV-1a hash, configurable initial capacity, resizes at 0.75 load.

API: `ht_create`, `ht_create_with_allocator`, `ht_destroy`,
`ht_put`, `ht_get`, `ht_remove`, `ht_size`, `ht_iter`.

#### avlhash

A **second** hashing mechanism for the no-malloc, fixed-budget case.
Where `hashtable` is string-keyed, malloc-backed, and chains collisions,
`avlhash` is **generic** (any fixed-size payload + a caller `hash_fn` and
`cmp_fn`), **caller-provides-the-pool**, and resolves collisions with
**AVL trees** instead of chains — so a hot or adversarial bucket
degrades to O(log n), never O(n). On a fast MCU the log-n insert/traverse
is well within budget.

All buckets draw entry nodes from **one combined node pool** + free list
(via the shared `avl_core` engine, which also backs `tree`'s AVL path —
no duplicated balancing code). You size the pool once for the *total*
live entries across the whole table, independent of bucket count
(`AVLHASH_POOL_BYTES` macro + `avlhash_pool_bytes()`). Bucket count is
fixed at init (the no-malloc tradeoff — pick it for spread; a collision
costs a tree level, not a probe storm). Set semantics; `avlhash_foreach`
visits bucket-by-bucket, in-order within each bucket.

API: `avlhash_init`, `avlhash_clear`, `avlhash_insert`, `avlhash_find`,
`avlhash_contains`, `avlhash_remove`, `avlhash_count/empty/full`,
`avlhash_foreach`.

#### ring_buffer

Fixed-capacity circular buffer. Caller-provided storage. Memcpy
semantics — any element size works. Overwrites oldest element on
push when full.

For reject-on-full semantics (a bounded FIFO queue), see `fifo_queue`.

API: `rb_init`, `rb_reset`, `rb_push`, `rb_pop`, `rb_peek`,
`rb_peek_at`, `rb_count`, `rb_empty`, `rb_full`.

#### fifo_queue

Bounded FIFO queue with reject-on-full semantics. Thin wrapper
around `ring_buffer` that fails on full instead of overwriting.

API: `fifo_init`, `fifo_push` (returns success), `fifo_pop`,
`fifo_peek`, `fifo_count`, `fifo_empty`, `fifo_full`.

#### stack

Fixed-capacity LIFO stack. Caller-provided storage. Reject-on-full.

API: `stack_init`, `stack_reset`, `stack_push`, `stack_pop`,
`stack_peek`, `stack_count`, `stack_empty`, `stack_full`.

#### slist / dlist

Linked lists over a caller-provided **node pool** (no malloc). You hand
the list a byte buffer; it carves nodes from it and keeps an internal
free list, rejecting inserts when the pool is exhausted — the same
fixed-capacity discipline as the rest of the library. Nodes are
addressed by 32-bit index, so the structure and the sizing math are
identical on 32- and 64-bit hosts. Both ship a compile-time size macro
(`SLIST_POOL_BYTES` / `DLIST_POOL_BYTES`, for static arrays and
`_Static_assert`) and a matching runtime function (`slist_pool_bytes` /
`dlist_pool_bytes`, for bump arenas) — they agree.

Node overheads stay **lean and per-type** (not unified): `slist` 4 B,
`dlist` 8 B, `tree`/`avlhash` 16 B. For one-place sizing,
`containers_config.h` defines overridable `GARBAGE_*_DEFAULT_NODES`
knobs (same `#ifndef`/`-D` idiom as `config.h`), and each container adds
a `*_DEFAULT_POOL_BYTES(elem)` macro on top of its explicit
`*_POOL_BYTES(cap, elem)`.

`slist` is the **lean** one: a single link per node (4 bytes + payload),
forward-only iteration, O(1) push/pop at the front and O(1) push at the
back (`pop_back` is O(n)). Use it where memory is tight — e.g. the
VM/guest side.

`dlist` is the **richer** one: two links per node, push/pop at both ends
all O(1), and both forward (`begin`/`next`) and backward
(`rbegin`/`prev`) iteration. Use it on the host or when you need those
operations.

API (slist): `slist_init`, `slist_clear`, `slist_push_front/back`,
`slist_pop_front/back`, `slist_front/back`, `slist_count/empty/full`,
`slist_begin/next/get`.
API (dlist): the same shape plus `dlist_rbegin`/`dlist_prev`.

#### tree

An **ordered binary tree** over a node pool, with a balancing discipline
chosen at init: `TREE_BST` (plain unbalanced — smallest per-insert work,
but O(n) worst case on sorted input) or `TREE_AVL` (height-balanced —
O(log n) guaranteed regardless of insertion order, no sorted-input
footgun). One instance uses one discipline for its life; you don't mix.

The key property: **the same walk works for every discipline.**
`tree_begin`/`tree_next` is one shared in-order traversal that yields
elements in sorted order whether the tree is a BST or an AVL —
`tree_rbegin`/`tree_prev` walk descending. `tree_find`/`tree_contains`
are likewise shared. So a developer learns one iteration idiom and one
lookup, and picks the insertion algorithm independently.

You supply a comparator at init; duplicate keys are rejected (set
semantics). Same node-pool sizing pair as the lists
(`TREE_POOL_BYTES` macro + `tree_pool_bytes()`), plus
`tree_pool_bytes_for_depth()` which returns the worst-case bytes to hold
*any* tree up to a given depth (a full tree — a bound, not exact).

API: `tree_init`, `tree_clear`, `tree_insert`, `tree_remove`,
`tree_find`, `tree_contains`, `tree_count/empty/full`,
`tree_begin/rbegin/next/prev/get`.

### math

#### fixed_point

Q-format fixed-point arithmetic. Five formats:
- `q15_t` / `q31_t` — audio samples
- `q16_16_t` — general-purpose DSP working format
- `q32_32_t` — phase accumulators
- `q48_16_t` — long-running counters with sub-unit precision

Each format provides add/sub/mul/div/mac/neg/abs (wrapping), plus
`sat_*` variants that saturate. Float and double conversions per
format. Cross-format conversions.

Header-only; the `.c` file exists for build consistency but is
essentially empty.

Use plain ops for phase accumulators (wrap is correct), use `sat_*`
ops for audio sample math (clip is correct).

#### fast_div

Fast integer division by a runtime-known divisor. Pays an upfront
cost to "prepare" the divisor (compute a magic reciprocal), then
each division becomes a multiply-and-shift.

On M0/M3 (no hardware divide; software UDIV is ~150 cycles): ~17x
faster than software division.

On M4 with hardware divide (~12 cycles): marginal as a non-inlined
function call, ~2.4x faster if inlined via LTO.

Four type variants: `u32`, `s32`, `u64`, `s64`. Each has a `_prepare`,
quotient-only, and combined quotient+remainder function.

Uses the Granlund-Möller algorithm with extensive comments in
fast_div.c explaining the math. Verified against plain `/` and `%`
across hundreds of divisor/dividend combinations.

API: `fdiv_<type>_prepare`, `fdiv_<type>`, `fdiv_<type>_qr`.

### audio

#### audio_mixer

Multi-channel audio mixer with parameterized output, per-channel
allocation, resampling, pan, looping, and optional clock sync.

Source formats: 8-bit unsigned/signed, 16-bit signed; mono or
stereo. Output: 1-16 bit resolution, signed or unsigned, 8-bit or
16-bit storage, mono or stereo. Per-channel source rate with linear
or cubic interpolation. Per-channel pan and looping.

Allocates everything at create time. After create, the render loop
is allocation-free. Pass your own allocator to `mixer_create_with_allocator`
if you want control over where the memory comes from.

Interpolation tradeoff:
- LINEAR: ~5-8 cycles/channel/frame on M0/M3. Acceptable for SFX.
- CUBIC: ~20-50 cycles/channel/frame. Better quality, suited for
  music/voice. The practical quality ceiling for upsampling use.

**Clock sync (v2):** create with `mixer_create_with_sync` to enable
drift correction against an external clock. The application
periodically calls `mixer_observe_sync` with the current pair of
internal-frame and external-tick counters; the mixer applies a
smoothed correction to per-channel playback rates. Under sync, all
channels go through the resampling path so correction applies
uniformly. Useful for tracking an external master clock (a video
clock, a network stream) when the mixer's internal clock would otherwise drift
relative to it.

API: `mixer_create`, `mixer_create_with_allocator`,
`mixer_create_with_sync`, `mixer_destroy`,
`mixer_set_volume`, `mixer_set_pan`, `mixer_mute`,
`mixer_channel_start`, `mixer_channel_stop`, `mixer_channel_reset`,
`mixer_write_channel`, `mixer_render`, `mixer_channel_buffered`,
`mixer_observe_sync`, `mixer_reset_sync`.

#### music_player

Intro-and-loop music playback on top of `audio_mixer`. Handles the
common game-audio pattern of a non-looping intro section followed
by a looping body.

The player borrows one mixer channel and feeds samples into it
over time. Source data is pulled through a single user-supplied
callback that the player calls when its internal streaming buffer
runs low. The callback receives an opaque stream ID, destination,
sample count, and offset — typically the user maps the stream ID
to an open file handle.

The player optionally maintains pinned heads — the first N samples
of the intro and/or loop kept resident in RAM. When playback
(re)starts, the pinned head plays first while the stream callback
catches up, giving rapid restart even when reading from SD card.

The intro→loop transition is sample-accurate and gap-free.

The stream callback is called synchronously from `music_update`,
which must run from non-real-time context (main loop or low-priority
task). The mixer's real-time render path is unaffected.

API: `music_create`, `music_create_with_allocator`, `music_destroy`,
`music_prime_intro`, `music_prime_loop`, `music_play`, `music_stop`,
`music_pause`, `music_resume`, `music_update`, `music_state`.

#### audio_pool

A block-based pool for sound effects held resident in RAM. Carves a
caller-provided region into fixed-size blocks; allocations are
refcounted handles, so a sample shared by several playing voices stays
alive until the last reference is released. Block-based (not
contiguous) so loading and unloading samples is cheap and
fragmentation-free — suited to a game that swaps effects in and out as
it changes levels. Designed to live in bulk memory (e.g. PSRAM) while
the mixer's working set stays in fast SRAM.

API: `audio_pool_init`, `audio_pool_alloc`, `audio_pool_retain`,
`audio_pool_release`, `audio_pool_sweep_vm` (reclaim everything one
owner allocated).

#### audio_pool_stream

Adapts a pooled (or any in-RAM) sample to the `music_player` stream
callback shape, so the same intro/loop machinery can play a
RAM-resident source, not just a file.

#### audio_arbiter

Places triggered voices onto a fixed set of mixer tracks. First-come
while tracks are free; tracks are owner-tagged so one VM's voices can
be swept when it exits. (A uniform integer-priority eviction policy is
specified in `docs/execution-model.md` for the multi-app configuration.)

API: `audio_arbiter_init`, `audio_arbiter_trigger`,
`audio_arbiter_stop`, `audio_arbiter_sweep_vm`.

#### audio_fft

A band meter over the mixed output: a 256-point FFT reduced to a small
number of log-spaced bands with 0–255 levels, for spectrum displays.
**Fixed-point, no libm** — a Q15 polynomial sine precomputes the
twiddle and Hann tables, the transform is integer radix-2, and the
level map is an integer log2. The capture is a cheap append on the
real-time render path; the (non-real-time) FFT update runs from the
service's process loop, never inside `mixer_render`.

API: `audio_fft_init`, `audio_fft_capture`, `audio_fft_update`,
`audio_fft_levels`.

#### audio_sink

The output-backend seam: a small vtable (`open`/`write`/`close`) that
lets the same rendered audio go to different destinations. Two backends
ship: a **WAV dumper** (hand-rolled 44-byte RIFF/WAVE PCM16 header,
zero dependencies) for writing renders to a `.wav` file, and a live
**Win32 waveOut** backend (`-lwinmm`, no other deps) whose blocking
write *is* the audio clock. This header also carries a small RIFF/WAVE
**parser** (`wav_parse`, `wav_to_mono_pcm16`) for loading drop-in `.wav`
assets.

API: `audio_sink_open`, `audio_sink_write`, `audio_sink_close`;
`wav_parse`, `wav_to_mono_pcm16`.

#### audio_service

Ties the mixer, pool, arbiter, FFT meter, and an output sink together
behind a `service_channel`, so it can run as a worker (a stand-in for a
dedicated audio core/coprocessor) while guest programs post
`SYS_AUDIO_*` requests to it over the channel. This is what the
`05_shell` host runs to give guests live sound. The render path stays
real-time; request handling and music streaming run from a separate
non-real-time pump.

API: `audio_service_create`, `audio_service_destroy`,
`audio_service_process`, `audio_service_render`, `audio_service_run`.

### storage

#### trashdrive

A small RAM-backed block device — a fixed-512-byte-sector
read/write interface over a caller-provided memory region. It
exists so you can layer a block-oriented filesystem on top of a
RAM/PSRAM region using the same `disk_*` seam an SD card would
present. (The in-repo `trashfs` does *not* need it — trashfs
operates on a region directly — so trashdrive is here for when
you bring an external block-device-consuming filesystem.)

Properties:
- Fixed 512-byte sectors.
- Caller provides the memory region. Minimum 16 KB, must be a
  multiple of 512 bytes.
- Region contents NOT touched by `trash_init` — formatting is the
  filesystem's job. Use `trash_clear` if you want to zero it first.
- No allocations: the `TrashDrive` struct is caller-declared, just
  a few pointers and counts. Init fills it in.

Typical wiring (excerpt — the diskio glue is NOT part of this
module; you write it for whatever filesystem you bring):

```c
static TrashDrive g_ram_drive;

void app_init(void) {
    static uint8_t psram_region[1024 * 1024];   // wherever you want it
    trash_init(&g_ram_drive, psram_region, sizeof(psram_region));
}

// In your project's diskio glue:
int disk_read(uint8_t *buf, uint32_t sec, uint32_t n) {
    return trash_read(&g_ram_drive, buf, sec, n) == TRASH_OK ? 0 : -1;
}
// ... similar wrappers for disk_write, etc.
```

API: `trash_init`, `trash_clear`, `trash_read`, `trash_write`,
`trash_sector_count`, `trash_sector_size`, `trash_total_bytes`.

#### trashfs

The native, public-domain read/write filesystem — what the shell
example and `vm_host_fs` use to give guests real files. It is
distinct from a removable-media FAT volume: trashfs is purpose-built
for a small in-RAM (or PSRAM/FMC-mapped) disk, operates **directly
on a memory region** (no block-device layer required), and is
case-preserving with hierarchical directories.

Layout: 128-byte blocks, 64-byte inodes, a free-block bitmap, and
directories stored as inode tables (with `.`/`..`). See
`docs/trashfs-format.md` for the on-disk format.

```c
#include "storage/trashfs.h"

static uint8_t region[64 * 1024];
static TrashfsVolume vol;

trashfs_format(region, sizeof(region));
trashfs_mount(&vol, region, sizeof(region));

trashfs_mkdir(&vol, "/scripts");

TrashfsFile f;
trashfs_open(&vol, "/scripts/foo.txt", TRASHFS_O_WRONLY | TRASHFS_O_CREAT, &f);
trashfs_write(&f, "hi", 2);
trashfs_close(&f);
```

API (selected): `trashfs_format`, `trashfs_mount`, `trashfs_open`,
`trashfs_read`, `trashfs_write`, `trashfs_lseek`, `trashfs_close`,
`trashfs_mkdir`, `trashfs_rmdir`, `trashfs_unlink`,
`trashfs_opendir`/`trashfs_readdir`. Errors mirror POSIX
(`NOT_FOUND`, `EXISTS`, `NOT_DIR`, `NOT_EMPTY`, `NO_SPACE`).

### memory

#### bump

A bump allocator: simplest possible allocator pattern. A region
plus a pointer that advances on each allocation. Allocations are
essentially free (pointer math plus alignment); you cannot free
individual allocations, only reset the whole arena at once.

Good for "allocate a bunch of related things, use them all, throw
them all away" workloads — per-frame allocations, per-request
state, per-script-load buffers, temporary work during init.

The arena's memory comes from either:
- A caller-provided buffer (`bump_init` with a region pointer)
- A slab_stack allocator instance (`bump_init_from_slab` — slab
  must be present and linked)

No per-allocation header. No magic number. Allocations are raw
pointers with no metadata. If you need corruption detection, use
slab_stack directly. The slab-backed bump path inherits slab's
header protections for the arena chunk itself.

Default alignment is 8 bytes (BUMP_DEFAULT_ALIGNMENT). Custom
alignment via `bump_alloc_aligned`.

Tracks a peak-water-mark (`b->peak_offset`) so you can tune the
arena size after deployment.

```c
static uint8_t arena[4096];
BumpAllocator b;
bump_init(&b, arena, sizeof(arena));

MyStruct *items[20];
for (int i = 0; i < 20; i++) {
    items[i] = bump_alloc(&b, sizeof(MyStruct));
    // ...
}
// Use items here.

bump_reset(&b);  // All pointers now invalid; arena reset to start.
```

API: `bump_init`, `bump_init_from_slab`, `bump_destroy`,
`bump_reset`, `bump_alloc`, `bump_alloc_aligned`,
`bump_used`, `bump_remaining`, `bump_capacity`, `bump_peak`.

#### slab_stack

A two-layer slab allocator with O(1) alloc and free. Designed for
embedded systems where predictable allocation behavior matters
more than squeezing out every byte.

Architecture:
- 16 power-of-2 bins (32B, 64B, 128B, ... up to 1MB)
- Each bin holds a fixed number of fixed-size blocks (config-driven)
- A 32-bit bitmap tracks which bins have free blocks (level 1)
- Each bin has a stack of pointers to its free blocks (level 2)
- Allocate = check bitmap, pop from stack. Free = push, set bit.

Properties:
- Caller provides the memory region. Allocator partitions it at init.
- Config struct specifies per-bin block counts; bins with 0 are unused.
- 8-byte header per block (4B magic + 4B bin index), outside the
  block: a request of exactly a bin's size (say 8 KB) takes that bin.
- Magic catches double-free, foreign pointers, and header corruption.
  Strip with `-DSLAB_NO_MAGIC` for release builds.
- No fallback to larger bins: if your bin is exhausted, alloc fails.
  This is by design — predictable failure beats hidden fragmentation.
- No splitting, no coalescing.
- Live stats embedded in the allocator struct as public read-only
  fields: `a->total_bytes_in_use`, `a->peak_bytes_in_use`,
  `a->bins[i].blocks_in_use`, `a->bins[i].peak_in_use`, etc.

Locking is user-supplied via callbacks. Pass `slab_null_locker` for
single-threaded use. For ISR-safe use, implement lock/unlock as
PRIMASK save/restore (save-state pattern: lock returns the saved
state, unlock takes it back).

```c
SlabConfig cfg = {0};
cfg.bucket_counts[0] = 32;   /* 32 blocks of 32 bytes */
cfg.bucket_counts[1] = 16;   /* 16 blocks of 64 bytes */
cfg.bucket_counts[2] = 8;    /* 8 blocks of 128 bytes */

size_t need = slab_required_bytes(&cfg);
static uint8_t pool[4096];   /* size for your config */

SlabAllocator a;
slab_init(&a, pool, sizeof(pool), &cfg, slab_null_locker);

void *p = slab_alloc(&a, 50);    /* gets a 64-byte block */
/* ... use p ... */
slab_free(&a, p);

/* Inspect usage directly: */
printf("Used: %zu / %zu (peak %zu)\n",
       a.total_bytes_in_use, a.total_bytes_managed, a.peak_bytes_in_use);
```

API: `slab_init`, `slab_destroy`, `slab_required_bytes`,
`slab_alloc`, `slab_free`,
`slab_bytes_used`, `slab_bytes_free`, `slab_bytes_peak`.

##### Using slab_stack as the project-wide allocator

Several modules in this library (hashtable, audio_mixer, music_player)
take `alloc`/`free` callbacks with `malloc`-compatible signatures:

```c
typedef void *(*alloc_fn)(size_t n);
typedef void  (*free_fn)(void *p);
```

`slab_alloc` and `slab_free` don't match these directly because they
take an allocator pointer as their first argument. To wire slab_stack
in as the project's allocator, write thin wrappers in your project
that close over your slab instance:

```c
/* In your project's memory.c (or similar): */

static uint8_t  g_pool[64 * 1024];
static SlabAllocator g_slab;

void *project_alloc(size_t n) { return slab_alloc(&g_slab, n); }
void  project_free(void *p)   { slab_free(&g_slab, p); }

void project_memory_init(void) {
    SlabConfig cfg = {0};
    cfg.bucket_counts[0] = 64;   /* tune to your workload */
    cfg.bucket_counts[1] = 32;
    cfg.bucket_counts[2] = 16;
    /* ... etc ... */
    slab_init(&g_slab, g_pool, sizeof(g_pool), &cfg, slab_null_locker);
}
```

Then pass the wrappers to any module that takes an allocator:

```c
project_memory_init();   /* must happen first */

HashTable *ht = ht_create(16, project_alloc, project_free);
AudioMixer *mix = mixer_create_with_allocator(8, 1024, 48000,
                                               &fmt, 0,
                                               project_alloc, project_free);
```

The library deliberately doesn't provide these wrappers itself — they
introduce a global, and the library is built to avoid globals so that
multiple independent allocators can coexist (one per Modbus master,
one per core, one per logical subsystem, etc.). Each project decides
its own integration shape.

**Thread safety:** the wrappers inherit the thread safety of the
underlying slab. If your slab is configured with `slab_null_locker`,
the wrappers are single-threaded. For multi-threaded or ISR-safe
use, configure the slab with an appropriate locker (typically
`__disable_irq`/`__enable_irq` saved-state pair on Cortex-M).

**Order of init:** the slab must be initialized before any module
that uses the wrappers. Failing this returns NULL from `project_alloc`
and the module's `create` will fail. Initialize slab very early in
your boot sequence.

### vm

#### vm_core, vm_loader, vm_ecall, vm_mailbox, vm_sched, vm_system, vm_host_stdio

A small RV32IMFDC virtual machine for running multiple guest programs
cooperatively on a single host. The "core" is a portable
switch-on-opcode interpreter; the supporting modules add an ELF32
loader, ECALL syscall routing, per-VM mailbox messaging, a
cooperative scheduler, and a top-level composition that wires it
all together.

Why this exists: dynamically loadable, sandboxable programs on
microcontrollers that don't have an MMU or a "real" OS. Programs
are built with stock `riscv32-unknown-elf-gcc` (or clang) — no
custom toolchain. Standard tools work: objdump, addr2line, etc.

Properties:
- **Single header to embed:** `vm_system.h` (which transitively
  pulls in the rest).
- **No mandatory allocator:** caller provides shared and local
  memory pools; everything is sub-allocated from those.
- **RV32IMFDC instruction set:** I (integer), M (multiply/divide),
  F and D (single and double floating point, IEEE 754), C
  (compressed). No atomics, no privilege levels. The floating point
  gives the same bits and flags on every host: round to nearest even
  on the host's own FPU (SSE, a Cortex-M7's FPU), the other four
  rounding modes and FPU-less hosts in a software IEEE 754 engine
  (`src/vm/vm_fpu.c`). Guests built soft-float (RV32IMC) run as before.
  The `hpmcounter3` CSR counts floating-point operations, for exact
  MFLOPS.
- **Four address regions** (top 2 bits of the 32-bit virtual
  address select): CODE, RODATA, DATA (per-VM private), SHARED
  (cross-VM, host-managed).
- **Up to 64 VMs per system** (`uint64_t` ready/blocked bitmaps
  in the scheduler).
- **Cooperative scheduling** with adaptive quantum and critical-
  section debt amortization. Guests yield voluntarily; the
  scheduler also wakes blocked guests when their message arrives
  or their timeout expires.
- **ECALL syscalls** in two ranges: Linux-compatible low numbers
  (SYS_EXIT=93, SYS_READ=63, SYS_WRITE=64) and a VM-specific
  range starting at 1024 (SYS_SELF, SYS_YIELD, SYS_ALLOC,
  SYS_SEND, etc.). Auto-installed by `vm_system_init`; hosts can
  add their own.
- **Optional host stdio bridge** (`vm_host_install_stdio`) for
  forwarding guest SYS_READ/SYS_WRITE to the host process's
  stdin/stdout/stderr — including raw-mode terminal input for
  TUI / game-style guests.
- **Three working examples in `examples/`**: load and exit, a
  yielding counter, two guests cooperating via mailbox, and a
  raw-mode keystroke dumper.

Public domain like the rest of the library. See the
`vm_*.h` headers for per-module ABI docs. See `examples/README.md`
for the runnable demos.

API surface (each module's `.h` has full docs):
- `vm_init`, `vm_step`, `vm_translate_*` (vm_core)
- `vm_load`, `VmBacking` (vm_loader)
- `vm_ecall_router_init`, `vm_ecall_register`, `vm_ecall_dispatch` (vm_ecall)
- `vm_mailbox_init`, `vm_mailbox_send`, `vm_mailbox_recv`,
  `vm_mailbox_whitelist_*` (vm_mailbox)
- `vm_sched_init`, `vm_sched_register`, `vm_sched_step` (vm_sched)
- `vm_system_init`, `vm_system_load_vm`, `vm_system_run`,
  `vm_system_step` (vm_system)
- `vm_host_install_stdio`, `vm_host_install_stdio_ex`,
  `VmHostStdioConfig` (vm_host_stdio)
- `vm_host_install_fs`, `vm_host_install_fs_atexit`,
  `vm_host_fs_reset`, `VmDirent` (vm_host_fs)

#### vm_host_fs — file syscalls for guests

Exposes POSIX-shaped file operations to guest VMs via ECALL:

| Syscall      | # | What it does |
|--------------|---|--------------|
| SYS_OPENAT   | 56 | open or create a file/dir; returns fd |
| SYS_CLOSE    | 57 | close a fd |
| SYS_LSEEK    | 62 | seek within an open file |
| SYS_READ     | 63 | (also handles file fds when fs installed) |
| SYS_WRITE    | 64 | (same) |
| SYS_MKDIRAT  | 34 | create a directory |
| SYS_UNLINKAT | 35 | remove a file or empty directory |
| SYS_RENAMEAT | 38 | rename or move within one mount (`-EXDEV` across mounts) |
| SYS_READDIR  | 120 | read one directory entry |

Syscall numbers match Linux's RISC-V generic ABI for compatibility
with stock libc wrappers (picolibc, newlib). The host backs them
with `trashfs` (a real read-write filesystem inside a RAM region)
and/or a read-only passthrough to a host directory, selected per
mount point.

The fd table holds up to `VM_HOST_FS_MAX_FILES` (default 16) open
files. fd 0/1/2 stay reserved for stdio (managed by
`vm_host_stdio`); file fds start at 3. The two modules cooperate
via a small setter hook so `read`/`write`/`close` work uniformly
across stdio and file fds.

Guests use POSIX-ish absolute paths. The first path component
selects a mount point (`/td0/...` → a trashfs volume, `/host/...`
→ the host-directory passthrough); a mount table maps each name to
its backend. The shell example mounts a trashfs RAM disk as `/td0`
and the host's `host_files/` directory as a read-only `/host`.

The VM has no concept of current working directory. The *at-style
syscalls require `dirfd = AT_FDCWD (-100)` and interpret paths as
absolute.

No external dependency: `vm_host_fs` links only `trashfs.c` (plus
the host platform). The tests (`test_vm_host_fs.c`) drive the full
syscall layer against a trashfs RAM disk.
## Roadmap

These are planned but not yet built:

- **the first board port** — the preemptive scheduler's systick,
  context-switch and idle hooks wired up on a microcontroller
  ([docs/scheduler-mcu-port.md](docs/scheduler-mcu-port.md))
- **moving_avg** — EMA and windowed moving average filters
- **matrix** — small fixed-size matrix operations (3x3, 4x4)
- **linear_regression** — basic least-squares fit
- **vendor tool** — interactive picker with dependency resolution

Build order is "when there's a real use case for it." Don't read
roadmap items as commitments; they're more like notes-to-self
about what direction this might go.

## Conventions

Across modules:

- 2-3 letter prefix per module matching its name (`ht_*`, `rb_*`,
  `mixer_*`, etc).
- Caller-provided storage for fixed-capacity modules; allocator
  pattern for dynamic ones.
- Functions returning `int` for success/failure use 0 / -1.
- Saturating ops named `sat_*`; plain ops wrap (matches native
  `int` behavior).
- All public APIs documented in their headers.
