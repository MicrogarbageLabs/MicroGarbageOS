# Microgarbage OS dev kit

Everything needed to write programs for Microgarbage OS and hosts that
run them, without the OS's source: the library, prebuilt for Linux and
Windows, with its headers; the guest runtime and the linker script for
the RISC-V programs; and the examples, each an
[hxide](https://github.com/MicrogarbageLabs/hxide) project.

```
include/                 the library's headers
lib/linux-x86_64/        libmicrogarbage.a, libmicrogarbage-presched.a
lib/windows-x86_64/      the same, built with MinGW-w64
examples/                hosts and guests, one hxide project per folder
examples/common/         guest.ld and the guest runtime (examples/common/guest/)
guest-sdk/               a guest program of your own, to copy and start from
docs/                    how the OS works
```

## What you need

- hxide. Its release
  ([github.com/MicrogarbageLabs/hxide/releases](https://github.com/MicrogarbageLabs/hxide/releases))
  has everything else with it: clang and lld, which build the RISC-V
  programs too, with no RISC-V GCC or sysroot, and MinGW-w64 for the
  Windows hosts.
- With an hxide built from source instead: clang and lld
  (`sudo apt install clang lld`), and MinGW-w64 for the Windows hosts
  (`sudo apt install gcc-mingw-w64-x86-64`).
- wine, to run the Windows hosts on Linux.

## Building the examples

Open a folder's project in hxide (`examples/01_hello/hello.hxproj`, ...)
and Build All Targets, then run the host (F5). Or, from a terminal:

```
cd examples/01_hello
hxide build --all-targets
./dist/host/debug/hello
```

Each project has a `host` target (Linux), a `host-windows` target
(`.exe`, cross-compiled) and a target for each guest. Builds land in
`dist/<target>/<config>/`, and the hosts find their guests there.
[examples/README.md](examples/README.md) says what each one shows.

## A program of your own

Copy `guest-sdk/` anywhere, edit `main.c`, and `hxide build`: it makes
`dist/debug/app.elf`. It needs nothing outside its folder. Put the
`.elf` in the folder the shell mounts as `/host`, and `run /host/app.elf`
in the shell. The shell is in the platform packages
(`microgarbage-linux-x86_64`, `microgarbage-windows-x86_64`) and in
`examples/05_shell`.

## A host of your own

Copy an example's folder and keep its project's paths pointing at
`include/`, `lib/` and `examples/common/`. A host links:

| Platform | Libraries |
|----------|-----------|
| Linux    | `-lmicrogarbage -lm -lpthread` |
| Windows  | `-static -lmicrogarbage -lm -lpthread -lwinmm -lws2_32 -lole32` |

`libmicrogarbage.a` runs the VMs with the cooperative scheduler.
`libmicrogarbage-presched.a` is the same library with the preemptive
scheduler (a thread per task, preempted by a systick). A host linking it
must also define `GARBAGE_SCHED_MODE=1`, because `VmSystem` changes with
the scheduler. Both libraries have the standalone preemptive scheduler
(`vm/presched.h`), which `06_scheduler` to `08_rtos_demo` use.

## License

Public domain (CC0); see LICENSE.
