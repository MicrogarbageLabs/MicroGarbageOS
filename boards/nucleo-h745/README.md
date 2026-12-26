# Nucleo-H745ZI-Q

Microgarbage OS's first board: an STM32H745, with a Cortex-M7 (480 MHz,
64 KB ITCM, 128 KB DTCM) and a Cortex-M4 (240 MHz) sharing 2 MB of flash
and about 1 MB of RAM. The plan splits them as
[docs/intercore-channel.md](../../docs/intercore-channel.md) describes:
the VMs and trashfs on the M7, and the peripherals (USB, Ethernet,
audio) on the M4.

## What runs so far

`cm7/` is the M7's program. The green LED (LD1) blinks as a heartbeat.
Microgarbage OS's shell runs in a VM on the board's own USB port (CN13):
open the port in a terminal (PuTTY, or `picocom /dev/ttyACM0`) and it
starts:

```
Microgarbage OS on the Nucleo-H745ZI-Q
Cortex-M7 at 400 MHz (buses 200 and 100 MHz) from the ST-LINK's 8 MHz, chip 0x450 rev 0x2003
The OS shell runs on the USB serial port (CN13): help there for its commands.
The board's own commands: help, once the OS shell exits (or on the ST-LINK's serial port and RTT).
VM shell -- type 'help' for commands
[/td0]
$ ls /host
  car.elf         26276
  count.elf       4772
  fire.elf        13964
  ...
[/td0]
$ /host/snake.elf
```

It's examples/05_shell's shell.elf, running in place from flash, with
two disks: **/td0**, a 64 KB RAM disk to write on, and **/host**, the
programs built into the firmware (car, count, fire, fsdemo, hello,
libcdemo, memdemo, snake, tiledemo, tuidemo, and the benchmarks:
coremark, linpack, linpacks, whetstone, fputest), copied at boot to a
second RAM disk of 224 KB. Both are trashfs, in D2's SRAM, and both
start over at reset. A program the shell runs gets its own VM, copied
to RAM. audiotest and musicplayer are left out: no sound yet.

`exit` leaves the OS shell for the board's command line on CN13, and
`vm shell` brings it back; reopening the port starts it too, if it
isn't still running. The board's command line is always on the onboard
ST-LINK's serial port (CN1) and RTT:

```
> info
STM32H745, chip 0x450 rev 0x2003, unique ID 003300413332510331303836
Cortex-M7 at 400 MHz, buses 200 and 100 MHz, from the ST-LINK's 8 MHz
up 16.376 s
> led red on
```

The commands: `help`, `info`, `led green|yellow|red on|off|toggle`,
`usb` (the link's state), `vm NAME`, `mem`, `bench NAME` (a benchmark
natively, below) and `reset`.

**The VMs:** the firmware links the library (`microgarbage-cm7`) and
builds the guests into flash (`cm7/vmhost.c`, `cm7/guests.c`). `vm NAME`
starts one on CN13: `shell`, or a program straight from flash (`vm
snake`). Their console is the USB serial port (`cm7/vm_console.c`);
while a guest runs, what's typed on CN13 goes to it. `mem` shows where
the memory went, the disks included, and how fast the VMs ran since
the last `mem`. Up to 3 VMs, each with 16 KB for its data, heap and
stack; a program's code, and its constants, can be 16 KB each too (the
slab's largest block), or the shell says "not enough memory".

**The benchmarks** (examples/05_shell/host_files_src/bench/), from the
OS shell: `/host/coremark.elf` and so on. They use the VM's floating
point (the F and D extensions), which computes round to nearest even on
the M7's double-precision FPU (VADD.F64, VFMA.F64, VSQRT.F64) and the
other rounding modes in software, so the results are the same bits as
on a PC: fputest's hash and Linpack's and Whetstone's are the same here
as on Linux and Windows.

| Benchmark | This board, in a VM | This board, native | A desktop PC, in a VM (x86-64, Linux) |
|---|---|---|---|
| CoreMark (integer) | 554 CoreMark/s (56.7 interpreted) | 1867 CoreMark/s (3x) | 795 CoreMark/s |
| LINPACK n=32, double | 13.2 MFLOPS (1.24 interpreted) | 43.7 MFLOPS (3x) | 20 MFLOPS |
| LINPACK n=32, single | 14.2 MFLOPS (1.23 interpreted) | 84.1 MFLOPS (6x) | 20 MFLOPS |
| Whetstone | 62.6 MWIPS (11.3 interpreted) | 353 MWIPS (6x) | 210 MWIPS |
| fputest | hash cc41f685, the same | (RISC-V only) | cc41f685 |

**Native:** the board's command line runs the same benchmarks compiled
for the M7 itself, at -O2: `bench coremark`, `bench linpack`, `bench
linpacks`, `bench whetstone` or `bench all` (`exit` the OS shell first,
or use the ST-LINK's serial port or RTT). They're built from the same
sources as the VM's programs (`bench/nbench.hxproj`), Whetstone with the
same math library, and print the same hashes: the M7's FPU and the VM's
floating point agree to the bit. fputest has no native build: it's
RISC-V assembly.

Interpreted code runs about 33 times slower than native (in the
translator, 5 to 10 times), floating point
in double precision no worse than integer: a native double operation
takes the M7's FPU several cycles too, where the VM's cost is mostly
the same per instruction whatever it does. Single precision is the
exception, 68 times: natively it's twice as fast as double (the M7's
FPU, and half the memory), and in the VM no faster.

In the VM, floating-point instructions run less than half as fast as
integer ones (4.9 million a second in Whetstone, against 11.9): they take the
interpreter's slower path, through a call (`fp_dop` in
`src/vm/vm_core.c`), because their own handlers in its loop slowed the
integer ones by a tenth.

**The VMs' speed:** the interpreter runs about 11.9 million guest
instructions a second here, some 34 M7 cycles each, the ECALLs and
their services included. fire.elf at 120x40 draws its 50 frames a
second (it paces itself to that), a million guest instructions each.
What got it there from 1.9 million (measured with fire.elf):

| Change | Guest instructions a second |
|---|---|
| The instruction cache only | 1.9 million |
| The data cache on | 4.0 million |
| The decode cache (`src/vm/vm_core.c`) | 5.6 million |
| The PC and the count in locals, threaded dispatch | 6.7 million |
| fire.elf: one ECALL per frame for its random numbers, not per cell | 7.4 million |
| Basic blocks: decoded runs of instructions, one lookup and one budget check a block | 10.7 million |
| Loads and stores: the regions' bases and lengths in locals, one compare a check | 10.9 million |
| A dispatch jump in each handler again (`-mllvm -tail-dup-size`, `microgarbage.hxproj`) | 11.9 million |
| The translator, a prototype: hot blocks as Thumb-2 in the ITCM, chained | 21.4 million |
| Its blocks keep their busiest guest registers in M7 registers; indirect jumps through a table | 23.0 million |
| Its loads and stores checked inline against the data region, the rest by shared checks | 25.3 million |
| When its code fills the ITCM, only the oldest quarter goes | 26.0 million |
| Its code a third smaller: a shared entry, exits a BL and a word, 16-bit forms, one compare a check | 26.2 million |
| Its rarely run code described in data instead, and constants' addresses checked inline | 27.1 million |
| Its blocks go on past branches, jumps, calls and returns, and a loop keeps its registers | 30.8 million |

The blocks took CoreMark from 36.1 to 49.6, Linpack from 1.04 to 1.21
MFLOPS and Whetstone from 9.3 to 11.1 MWIPS. Their cache holds 1024
decoded instructions in 12 KB, less than CoreMark's busy code, whose
blocks are decoded again as they're pushed out; at 4096 (52 KB with the translator,
`VM_DECODE_CACHE_BITS=12`) it scores 51.8, so the small cache costs
little here.

clang had folded every handler's dispatch into one shared indirect jump
(sampling the M7's PC showed an eighth of the time on it): the branch
predictor learns a jump's target per jump, and one jump for all of them
mispredicts most. Two `-mllvm` options in the library's release flags
copy it back into each handler, which took CoreMark from 50.7 to 56.7.
Fusing common pairs of instructions into one operation (an ADDI and a
branch, two ADDs) was tried too, and dropped: with blocks, a dispatch
costs too little now for it to show.

**The translator** (a prototype, `include/vm/vm_jit.h`,
`src/vm/vm_jit_t2.c`): a block that has run 64 times becomes a Thumb-2
function in the ITCM (`cm7/vmhost.c` gives it the 63 KB), the guest's
registers in memory and each load and store checked as the
interpreter's fast path checks it. It goes on past the block's end, up
to 64 instructions: to the side of a branch that has run more so far,
through a jump or a call to where it goes, and back from that call. The
branch's other side leaves partway, out of line, giving back what it
didn't run. It stops at a branch back, unless that's to its own start:
that's a loop, whose registers stay in place from turn to turn, and each
turn costs only its count. Blocks branch straight to each
other, each taking its instruction count off one kept in r1 for the
run (a subtract and a branch), and an indirect jump (a return, a function pointer) finds its
target's block in a table of 256, cleared when the translations or the
VM's code change. Each block keeps the guest registers it uses most, up
to six, in r4-r9, loading those it reads as it needs them and storing at each exit
those it wrote: outside the translated code VmCpu's registers are the
guest's, so a task switch costs nothing more. A load or store checks
its address inline against the data region (the stack, globals and
heap), whose base and length (less 8) stay in r10 and r11 for the run,
in one compare for the bounds and the alignment both (the offset rotated
right by the alignment's log2, against the length shifted as far); anything
else (a constant in RODATA, the shared region) goes through a check
shared by every access of its size and kind. Integer instructions, and the F and D extensions' common ones
on the VFP (loads and stores, arithmetic, fused multiply-adds, sign
injection, compares, conversions from integers, and single precision's
moves), round to nearest even as the interpreter's host path computes
them, with FPSCR.DN for RISC-V's NaN; a single's operands are checked
for their NaN box, and its results boxed. Where the interpreter
corrects the host (UF in the subnormal range, a fused multiply-add's
NaN, an operand not boxed) the block stops and the interpreter does
that instruction again. Anything else (an access its check turns down,
a division, another rounding mode, a system call) goes on in the
interpreter from that instruction, so every result, flag and trap is
the interpreter's. What blocks share is in one place: the entry the
interpreter calls, which saves registers and loads the run's, and the
ways back, each a BL with the guest PC in the word after it (linking
an exit writes a B.W over its BL); and the code uses 16-bit forms
where the registers allow. An instruction that has to stop has no code
of its own to put things back: a few bytes say what to (its PC, the
instructions and flops not run, the registers to store), and C reads
them (`vm_jit_stopped`). An address known when it's translated (a
constant in RODATA) needs only its region's length checked, inline. A
RISC-V instruction in CoreMark takes 20 bytes, and all of its busy code
54 KB, the same instructions often in more than one block: it fits, and
stays. (It only just does: a block that's 16 instructions long already
ends where another translation starts, for that.) The translations
fill the ITCM's 63 KB in four chunks, in
turn: when the next block won't fit, only the oldest chunk's
translations go (the exits elsewhere linked into it put back, the jump
table's entries into it forgotten), so what's hot now, soon translated
again, stays in the newer three. A VM's turn (`cm7/vmhost.c`) is
20,000 instructions, ending at a block's start rather than partway in
(`vm_step_slice`): ended partway, the next turn began at a PC that
starts no block, so each turn built a new one, filling the block cache,
whose flush took every translation with it (CoreMark 337 to 409; the
longer turn, 409 to 435). In a VM: CoreMark 56.7 to 554, 30% of
native; Linpack 1.24 to 13.2 MFLOPS in double precision and 1.23 to
14.2 in single; Whetstone 11.3 to 62.6 MWIPS; fputest, whose code is
more than the block cache holds, 6.8 s either way. The M7's library turns it on (`VM_JIT=1`,
with a block cache of 4096 instructions, 52 KB of DTCM), and every hash
is the same.

Putting the interpreter in ITCM, or the old decode cache in DTCM, made
no difference: with the caches on, flash and AXI SRAM keep up. The block
cache is in DTCM anyway (`.dtcmbss`), out of the data cache's way.

- **No CubeMX or ST HAL:** about 1900 lines in all, comments aside:
  startup code, a linker script, a USB driver, and the registers it uses
  (`common/h745.h`).
- **Clock:** the M7 at 400 MHz, AXI and AHB (and the M4) at 200, APB at
  100, from PLL1 (`cm7/clock.c`). Its input is the 8 MHz clock the
  onboard ST-LINK feeds the chip's HSE pin, from the ST-LINK's crystal,
  whenever CN1 has power (from a PC or a USB charger); without it, the
  64 MHz internal oscillator, which is about 0.2% off. Both caches are
  on, instruction and data: nothing needs cache maintenance yet (no
  DMA; USB's packets go through FIFOs), but a DMA buffer in cached SRAM
  will.
- **Why 400 MHz, not 480:** this board is wired for direct SMPS supply
  (the SMPS powers the core, the LDO is off), and the top voltage scale
  that allows is VOS1, whose top speed is 400 MHz. 480 MHz needs VOS0,
  which needs the LDO: first the board's solder bridges changed as ST's
  UM2408 describes, then `clock.c` set to match. The supply setting must
  match the wiring. LDO mode on direct SMPS wiring leaves the chip unable
  to start; "SMPS feeds the LDO" puts 1.8 V on the core and can damage it.
  `clock.c` writes direct SMPS only, and stays on the 64 MHz oscillator
  (and says why) if the supply was already set otherwise since power-on,
  or if any step's ready bit never comes.
- **Memory:** code in flash bank 1, data and the stack in DTCM, and the
  interpreter's 52 KB block cache. In AXI
  SRAM, the library's bss and the VMs' slabs (176 KB), together 281 KB,
  then the heap. D2's SRAM (288 KB) holds the two RAM disks
  (`cm7/h745_cm7.ld`); its clocks are off after reset.
- **The platform layer:** SysTick counts milliseconds, at the core's clock, for
  `host_platform_monotonic_ms`, and `host_platform_sleep_ms` sleeps with
  WFI (`cm7/board.c`).
- **USB:** a CDC ACM serial device (`cm7/usb_cdc.c`), full speed, on
  the USB2 OTG_FS core and its internal PHY, which CN13 is wired to.
  Its 48 MHz comes from PLL3 off the ST-LINK's 8 MHz, or without
  that, from the HSI48, which the CRS trims to the host's start-of-frame
  packets. One trap: the core's clock for an external (ULPI) PHY is left
  on during sleep after reset, and while it is, the core can't hear the
  bus whenever the M7 is in WFI. The host then fails with "device not
  accepting address", error -71. `usb_cdc_init` turns it off. The USB ID is
  pid.codes's test ID, 1209:0001, which is only for testing on your own
  desk; a board that's given to others needs an ID of its own.
- **Faults** blink the red LED (LD3) fast.
- **The M4** has no program yet. It boots from bank 2 (0x08100000), finds
  it empty and locks up, which is harmless. OpenOCD reports it when it
  connects ("clearing lockup after double fault").

## Building

```sh
cd boards/nucleo-h745
hxide build                  # dist/cm7/debug/blink-cm7.elf
hxide build release          # dist/cm7/release/blink-cm7.elf
```

Both link Microgarbage OS's library for the M7, and build in the guests
from examples/05_shell, so build those first:

```sh
hxide build release -t cm7                                   # in the top folder
(cd examples/05_shell && hxide build release -t shell)
(cd examples/05_shell/host_files_src && hxide build release --all-targets)
(cd boards/nucleo-h745/bench && hxide build release --all-targets)   # the native benchmarks
```

The compiler doesn't notice when a guest ELF changes: touch
`cm7/guests.c` after rebuilding them.

hxide's release has the clang and the Cortex-M newlib it needs.

## Flashing, and seeing the output

With OpenOCD (`sudo apt install openocd`, whose udev rules let you use
the probe without sudo) and an ST-LINK, the board's own or one on the
SWD/JTAG header:

```sh
openocd -f interface/stlink-dap.cfg -c "transport select dapdirect_swd" \
        -c "set DUAL_CORE 1" -f target/stm32h7x.cfg \
        -c "init; targets stm32h7x.cpu0" \
        -c "program dist/cm7/debug/blink-cm7.elf verify reset" -c shutdown
```

`stlink-dap` (not the older `hla` driver) reaches both cores. GDB can
attach on port 3333 for the M7 and 3334 for the M4.

The firmware keeps the M7's debug clocks on while it sleeps
(`DBGMCU_CR`), since its main loop is in WFI. A board fresh from a power
cycle that's running an older program may not have them on: if OpenOCD
says `Cortex-M PARTNO 0x0 is unrecognized`, set them through the system
port first, by adding this before `program`:

```sh
        -c "targets stm32h7x.ap2; mww 0x5C001004 0x00600007" \
        -c "targets stm32h7x.cpu0; stm32h7x.cpu0 arp_examine" \
```

**The ST-LINK's serial port** (CN1) is USART3 at 115200 8N1, on PD8
(TX) and PD9 (RX), which the onboard ST-LINK passes to USB as
`/dev/ttyACM0` or so on Linux (a COM port on Windows). In PuTTY: Serial,
that port, 115200. A USB-serial adapter on those pins works too. Press
Enter for a prompt: the banner goes out at startup, before you open it.

**The board's own USB port** (CN13) is a serial port of its own, made by
the firmware (`cm7/usb_cdc.c`): another `/dev/ttyACMn`, any speed. Its
banner comes when the terminal opens the port.

On Linux your user needs access to the ports. The ST-LINK's usually
comes with a udev rule that grants it to whoever is logged in; for
CN13's, add one, or be in `dialout`:

```sh
echo 'SUBSYSTEM=="tty", ATTRS{idVendor}=="1209", ATTRS{idProduct}=="0001", TAG+="uaccess"' \
  | sudo tee /etc/udev/rules.d/70-microgarbage-nucleo.rules
sudo udevadm control --reload && sudo udevadm trigger
```

CN13 can't power the board: power it first, through CN1 from a PC or a
USB charger, then plug in CN13.

**RTT** has the command line too, through any ST-LINK. The program
writes into a buffer in RAM, and OpenOCD reads it while the program runs,
and passes what you type back:

```sh
openocd -f interface/stlink-dap.cfg -c "transport select dapdirect_swd" \
        -c "set DUAL_CORE 1" -f target/stm32h7x.cfg \
        -c "init; targets stm32h7x.cpu0" \
        -c 'rtt setup 0x20000000 0x20000 "SEGGER RTT"' -c "rtt start" \
        -c "rtt server start 9090 0"
nc localhost 9090            # in another terminal
```

## Layout

```
nucleo-h745.hxproj   the hxide project: a target per core (cm7 so far)
common/              for both cores: the registers (h745.h), RTT
cm7/                 the M7's program: startup, clocks, board, USB serial, shell, the VMs and their console, newlib's syscalls, main, linker script
bench/               the OS shell's benchmarks built natively for the M7, for the bench command (a library each, at -O2)
```
