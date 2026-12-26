# Microgarbage OS: architecture overview

The diagrams come from one [hxuml](https://github.com/MicrogarbageLabs/hxuml)
file, [microgarbage.hxuml](microgarbage.hxuml), with a sheet for each view.
Open it in hxuml to edit. To export it again:

```sh
hxuml --export docs/architecture/arch.svg docs/architecture/microgarbage.hxuml
```

## What it is

Microgarbage OS runs ordinary C programs, compiled for 32-bit RISC-V
(RV32IMFDC), inside virtual machines. It runs on a microcontroller (the
Nucleo-H745ZI-Q's Cortex-M7) and on a PC (Linux or Windows). The same guest
ELF runs on both and gives the same bits, floating point included. The OS is
a portable C library, `libmicrogarbage`. A port supplies a small HAL: time,
a console, and optionally threads and a place to put translated code.

## 1. Layers

![Layers](arch-Layers.svg)

The layers, from the top:
- **Guest programs:** the OS shell and apps, built with the guest runtime
  (`examples/common/guest`), which wraps ECALLs.
- **VM layer** (`src/vm`):
  - `vm_core` interprets the guest, through a cache of decoded blocks.
  - `vm_jit_t2` translates hot blocks into Thumb-2 code on the M7.
  - `vm_fpu` implements the F and D extensions.
  - `vm_loader` maps ELF files into memory.
  - `vm_system` owns the VMs, memory slabs and mailboxes.
  - The scheduler runs the VMs.
  - `vm_ecall` routes system calls.
- **Host services** (`vm_host_*`): stdio, files and spawning, the TUI, audio
  and platform calls, each registered into the ECALL router.
- **Libraries:** storage (trashfs, hxFAT), audio, memory (slab allocator),
  containers and fixed-point math. They don't depend on the VM, except for
  audio's service channel.
- **Bring-your-own HAL:** a few interfaces that each port implements.

## 2. Where it runs

![Deployment](arch-Deployment.svg)

- **PC:** a host program (`examples/05_shell`) links the library. A host
  folder appears to guests as `/host`, and the console is stdio, a pty or TCP.
- **Nucleo-H745ZI-Q:** the firmware links the M7 build of the library. Its
  memory is used like this:
  - ITCM holds translated code.
  - DTCM holds the block cache and the stack.
  - AXI SRAM holds the VMs' slabs.
  - D2 SRAM holds two trashfs RAM disks, `/td0` and `/host`.
- **Consoles:** the OS shell runs on the USB serial port (CN13). The board's
  own command line is on the ST-LINK's serial port and RTT.
- **The M4** isn't used yet. It's planned for peripherals.

## 3. The VM's structures

![VM structures](arch-VM-structures.svg)

- **`VmSystem`** owns up to 64 `VmCpu`s, their mailboxes, the ECALL router
  and the scheduler.
- **`VmCpu`** holds the registers, the four memory regions, trap state,
  blocking state and counters.
- **Scheduler selection:** behind `VmSchedOps`, either the cooperative
  scheduler (one thread, round-robin quanta) or the preemptive one (a thread
  for each VM, under `presched`). `GARBAGE_SCHED_MODE` picks it at build
  time.
- **Traps:** a trap goes to the system's `VmTrapHandler`, which resumes the
  VM or terminates it.

## 4. A guest's memory

![Guest memory](arch-Guest-memory.svg)

The top two bits of an address pick one of four regions:

| Address | Region | Access |
|---|---|---|
| `0x0000_0000` | code | read-only, executable |
| `0x4000_0000` | read-only data | read-only |
| `0x8000_0000` | data, heap and stack | read and write |
| `0xC000_0000` | SHARED | read and write, shared by all VMs |

An optional L2 PSRAM half sits at `0xE000_0000`.
- **Faults:** any access outside its region, a store to a read-only region
  and a misaligned access each raise a fault.
- **Loading:** code and read-only data either run in place from the image
  (XIP) or are copied into RAM. Data is always in RAM.
- **Isolation:** only SHARED and L2 can be reached by other VMs. A
  configurable ownership check there is planned, on by default on chips
  without an MPU.

## 5. Running a block

![Running a block](arch-Running-a-block.svg)

How `vm_step` runs instructions:
- **Blocks:** it decodes straight-line code into blocks once, and keeps
  them in a cache, found through a hash table.
- **Interpreting:** a block runs one handler per instruction, with no fetch
  or lookup between instructions.
- **Translating:** with the translator (`VM_JIT`, on the M7 build), a block
  becomes Thumb-2 code on its 64th run, and that goes on past the block's
  end along the likelier side of each branch. Translated blocks branch straight to
  each other, and each takes its instruction count off a shared counter as
  it starts, which keeps time slices exact.
- **Falling back:** anything the translator doesn't handle returns to the
  interpreter at that exact instruction: an access its check turns down, a
  division, a float operation or a system call. So results and traps are
  always the interpreter's.

On the M7, CoreMark in a VM scores 554 with the translator, against 56.7
interpreted and 1,867 native.

## 6. A scheduling round

![Scheduling round](arch-Scheduling-round.svg)

![VM states](arch-VM-states.svg)

Each cooperative round does the following:
1. Wakes any VMs whose wait has ended: yields, sleep deadlines and mailbox
   timeouts.
2. Picks the next ready VM, round-robin.
3. Runs it for a quantum, less any debt it ran up inside a critical
   section.
4. Handles how its quantum ended:
   - **A system call** is handled on the spot. Then the VM either continues
     with the rest of its budget, or blocks.
   - **A trap or a halt** goes to the trap handler, or takes the VM off the
     scheduler.

With nothing ready, an idle handler sleeps until the next deadline.

## 7. A system call, and spawning a program

![A system call](arch-A-system-call.svg)

A guest's `ecall` ends `vm_step` with `VM_STEP_ECALL`. The scheduler hands
it to the router, which calls the registered service, the stdio service
here. The service reads the guest's memory through the VM's checked copy
functions and writes to the console transport. The result goes back in
`a0`, and the guest continues after its `ecall`.

![Spawn and wait](arch-Spawn-and-wait.svg)

`SYS_SPAWN_AND_WAIT` loads a child VM from a file, then blocks the parent
until the child exits. The parent then wakes with the child's exit code.

## 8. Bring your own HAL

![BYO HAL](arch-BYO-HAL.svg)

A port provides:

| Seam | What it is |
|---|---|
| `host_platform.h` | a millisecond tick, a wall clock, sleep, and stop requests (`src/host/platform_stub.c` is the template to copy, with weak defaults) |
| `VmHostTransport` | the console: non-blocking read, write, flush, raw mode |
| `ChannelTransport` | notify and wait, for the service channels (threads on the PC; a hardware semaphore to the M4 is planned) |
| lockers | `VmMailboxLocker` and `SlabLocker`, needed only under the preemptive scheduler |
| hooks | the trap and idle handlers, the TUI's output, and `vm_jit_set_code_buffer` for executable RAM |

How each port fills them:
- **PC:** POSIX and Windows implementations ship in `src/host` and `src/vm`.
- **Nucleo-H745:**
  - `board.c` provides the tick (SysTick), sleep (WFI) and the UART.
  - `vm_console.c` provides the USB console transport.
  - `vmhost.c` gives the translator the ITCM and sets up the RAM disks.

## 9. Storage

![Storage](arch-Storage.svg)

Guests open files through `vm_host_fs`'s mount table, which can hold three
kinds of mount:
- **A host folder:** read-only, on a PC.
- **trashfs volumes:** RAM disks with 128-byte blocks.
- **hxFAT volumes:** FAT12/16/32 or exFAT. hxFAT sits on a block-device
  interface, which can be a RAM drive or a disk image today, with an SD card
  driver planned.

## Not built yet

- The M4's firmware, and the channel between the cores.
- The preemptive scheduler on a microcontroller (`docs/scheduler-mcu-port.md`).
- The SD card driver.
- The SHARED-region ownership check.
- In the translator: float operations, register allocation, saving
  translations to trashfs, and translating ahead of time on the host.
