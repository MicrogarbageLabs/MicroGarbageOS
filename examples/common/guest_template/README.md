# microgarbage guest SDK — app template

A self-contained skeleton for a microgarbage VM guest (RV32IMC, or
RV32IMFDC for hardware floating point: `app.hxproj` says how). **Copy
this whole directory anywhere**, edit `main.c`, and build it with
[hxide](https://github.com/MicrogarbageLabs/hxide). That's all you need:
hxide's release has its compiler with it (clang and lld, which build
RISC-V as they are; no RISC-V GCC or sysroot), and everything else is
vendored here. No microgarbage repo required.

## Build

Get hxide's release
([github.com/MicrogarbageLabs/hxide/releases](https://github.com/MicrogarbageLabs/hxide/releases)),
or use the one you have, then here:

```sh
hxide build            # dist/debug/app.elf
hxide build release    # dist/release/app.elf
```

Or open `app.hxproj` in hxide. Copy `app.elf` where your host loads guests (e.g. a
microgarbage shell's `/host` directory) and `run app.elf`.

## Layout

- `main.c` — your code; execution starts at `int main(void)`.
- `include/` — host hooks + a freestanding mini-libc:
  - `vm_runtime.h` — core syscalls (`SYS_*`), `spawn`, time, rand, exit
  - `audio.h` — mixer / SFX / streaming music / FFT meter
  - `tui.h` — extended-char TUI + PuTTY mouse
  - `fs.h` — files + directories (open/read/write/lseek, readdir, mkdir, remove)
  - `<stdio.h> <stdlib.h> <string.h> <time.h>` — routed to the host
  - `<math.h>` — sin, exp, log, sqrt and the rest, for hard-float apps (`src/mg_math.c`)
  - `containers/`, `math/` — optional data structures + fixed-point
- `src/` — the runtime linked into every build (`vm_runtime.c`, `tui.c`)
  plus the opt-in `containers/` + `math/` sources, and `mg_math.c`.
- `guest.ld` — linker script (3 regions + stack; `ENTRY(_start)`).

## Optional tools (containers / math)

They're opt-in so unused code isn't linked. Tick the file in hxide's
project window, or add a line to `app.hxproj` such as
`exclude = !src/containers/ring_buffer.c`, then `#include "containers/ring_buffer.h"` in your code. Mind the
inter-dependencies (`fifo_queue` needs `ring_buffer`, etc.).

## Regenerating

This bundle is generated from the microgarbage repo by
`examples/common/package-guest-sdk.sh`. Re-run
that to refresh it against the latest runtime/hooks.
