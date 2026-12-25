# Examples

Hosts that embed the VM, and the guests they run, roughly simplest
first. Each folder is an hxide project (`NAME.hxproj`): open it in
hxide and Build All Targets, or run `hxide build --all-targets` in the
folder. Every project builds:

- **the host** for Linux (`host`) and for Windows (`host-windows`,
  cross-compiled with MinGW-w64), linked with `libmicrogarbage.a`;
- **the guests**, RISC-V programs (RV32IMC, and RV32IMFDC for the benchmarks) cross-compiled by clang
  and linked by lld with `common/guest.ld`, one target each.

Everything lands in `dist/<target>/<config>/`. Run a host from its
folder (or press F5 in hxide): it finds its guests there, or takes
their paths as arguments.

## What you need

- [hxide](https://github.com/MicrogarbageLabs/hxide)'s release. It has
  everything that builds the examples with it: clang and lld, which build
  the RISC-V guests as they are (no RISC-V GCC or sysroot), and MinGW-w64
  for the Windows hosts. (An hxide built from source uses the clang, lld
  and MinGW-w64 you install: `sudo apt install clang lld gcc-mingw-w64-x86-64`.)
- wine, to run the Windows hosts on Linux.
- The library. In the dev kit it's in `lib/linux-x86_64/` and
  `lib/windows-x86_64/`. In the repo, build it at the top first:
  `hxide build release -t linux` and `hxide build release -t windows`.
  The projects look in both places.

## The examples

| Folder          | What it shows |
|-----------------|---------------|
| `01_hello`      | The smallest embedding: one guest, SYS_WRITE and SYS_EXIT. |
| `02_counter`    | Cooperative scheduling with SYS_YIELD, and a host loop that steps the VM. |
| `03_mailbox`    | Two guests talking through SYS_SEND and SYS_RECV: the "VM OS" pattern. |
| `04_keydump`    | Raw-mode terminal input through SYS_READ: the start of TUI work. |
| `05_shell`      | The OS as a program: a shell over a RAM disk (`/td0`) and a host folder (`/host`), running programs from it. Two projects: `shell.hxproj`, and `host_files_src/apps.hxproj` for the programs. |
| `06_scheduler`  | The **preemptive** scheduler on its own: round-robin and strict-priority time slicing over native tasks. No guests. |
| `07_vm_task`    | One guest running *as* a preemptive task, time-sliced against a native task. |
| `08_rtos_demo`  | **Several** guests running at once as preemptive tasks; the systick interleaves their output. Built on the guest runtime. |

## Shared bits

- `common/guest.ld` — the linker script every guest uses: the VM's
  four address regions and where each section goes.
- `common/guest/` — the guest runtime: `_start`, the SYS_* calls,
  a small libc (`stdio.h`, `stdlib.h`, `string.h`, `time.h`), the
  TUI, audio and files. `08_rtos_demo` and the shell's programs are
  built on it.
- `common/guest_template/` — a guest program of your own to start
  from. `common/package-guest-sdk.sh` makes it a folder that builds
  anywhere: that's the dev kit's `guest-sdk/`, which the kit has in
  place of these two.

To start a host of your own, copy an example's folder and keep the
paths in its `.hxproj` (`../../include`, `../common/guest.ld`, the
library's folder) pointing where they belong.
