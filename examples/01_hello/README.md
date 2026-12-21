# Example 01: Hello, VM

The simplest possible embedding: load one guest, run it, see its output.

## What this demonstrates

- Setting up a `VmSystem` with caller-provided memory pools
- Installing the optional `vm_host_stdio` bridge so guest
  `SYS_WRITE` reaches host stdout
- Loading a guest ELF from disk
- Running the scheduler until the guest calls `SYS_EXIT`

The guest program itself is six lines of actual code — a single
`sys_write` call followed by `sys_exit`.

## Build and run

Open `hello.hxproj` in hxide, Build All Targets, then run the host (F5).
Or, in this folder:

```
hxide build --all-targets
./dist/host/debug/hello
```

`dist/host-windows/debug/hello.exe` is the same host for Windows. It needs the
library: the kit has it in `lib/`, and in the repo it's `hxide build release -t linux`
(or `-t windows`) at the top. See [the examples' README](../README.md).

Expected output:

```
Hello from inside the VM!
```

## Files

- `host.c` — host application (~80 lines, mostly setup boilerplate)
- `guest.c` — guest program (~25 lines)
- `guest_factorial.c`, `guest_squares.c`, `guest_minimal.c` — more guests
  (calls and the stack, multiply and divide, the smallest program the
  loader takes), which the VM's tests also run
- `hello.hxproj` — the hxide project: the host for Linux and Windows,
  and each guest

## What's next

- **02_counter** — guest yields cooperatively; demonstrates
  scheduling
- **03_mailbox** — two guests cooperating via inter-VM messages
- **04_keydump** — raw-mode terminal input
