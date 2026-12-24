# hxemu: a peripheral-level microcontroller emulator (design)

> Status: **design only**; nothing here is built yet. This
> may become its own repository; it lives here while it takes shape.

An emulator for whole microcontroller boards: a CPU core, the chip's
real memory map, peripheral models whose registers behave like the
silicon, and models of the parts on the board (sensors, flash, displays,
buttons) wired to those peripherals. Firmware is the same binary you
would flash, unmodified. You debug it from the IDE you already use,
through a software debug probe.

The point is to test against *models*: a sensor that ramps, a bus that
NACKs, a card that is pulled mid-write. These are faults that are hard
or slow to produce on a bench, and here they are scripted, repeatable
and runnable in CI.

CC0 like the rest of the tree: no third-party or vendored code. Other
emulators are studied for ideas, never copied (see [Prior art](#prior-art)).

## Goals

- **Unmodified firmware.** Vendor HALs (CubeMX, Arduino core, ASF,
  nRF SDK) run as built, at their real addresses.
- **Pluggable CPU cores, MAME-style.** One framework hosts several CPU
  families. Each family supports its variants through data, not forks.
  Harvard and von Neumann machines are the same mechanism (address
  spaces).
- **Peripheral fidelity where firmware notices.** Register side effects,
  flag ordering, clock gating, interrupt timing and DMA. Where the model
  is incomplete, it says so instead of returning 0.
- **Devices independent of peripherals.** A BME280 model attaches to "an
  I2C bus". It works unchanged behind an AVR TWI, an STM32 I2C or
  bit-banged GPIO.
- **Standard debug links.** GDB remote serial protocol first, so it
  works with gdb, VS Code, CLion and Ozone. Then a CMSIS-DAP probe, so
  it works with Keil, IAR, pyOCD and OpenOCD.
- **Deterministic.** The same inputs give the same run, bit for bit.
  Save states, rewind and reproducible CI failures all depend on this.

## Non-goals

- Analog or SPICE-level electrical simulation. Pins are digital levels
  with edges, and ADC inputs are numbers.
- Cycle-exact pipelines for superscalar cores such as the Cortex-M7.
  Timing there is approximate (see [Time](#time-and-scheduling)).
- A GUI as part of the core. Front ends (TUI, web, IDE panels) sit on
  top of a C API.

## Layers

```
 IDE / gdb / test scripts
        │ GDB RSP (TCP)   CMSIS-DAP (USB bridge)   control API (C / socket)
 ───────▼─────────────────────────────────────────────────────────────
 debug        breakpoints, watchpoints, step, register/memory access,
              CoreSight model (DHCSR, DCRSR, FPB, DWT, ITM) for Cortex-M
 ─────────────────────────────────────────────────────────────────────
 machine      board description → device tree, clock tree, wiring
 scheduler    virtual time, event queue, multi-CPU quantum interleave
 ─────────────────────────────────────────────────────────────────────
 cpu cores    avr (AVRe..AVRxt) · armv6m/v7m/v7em/v8m · rv32 (I/E/M/C)
 irq ctrl     avr vector table · NVIC · PLIC/CLIC        (devices, not core)
 ─────────────────────────────────────────────────────────────────────
 address      named spaces (PROGRAM, DATA, IO, XDATA, …), page tables,
 spaces       RAM/ROM fast path, MMIO dispatch, aliasing
 ─────────────────────────────────────────────────────────────────────
 peripherals  GPIO, timers, USART, SPI, I2C/TWI, ADC, DMA, RCC, NVM, WDT
              register maps generated from SVD / ATDF; behaviour by hand
 ─────────────────────────────────────────────────────────────────────
 wires        pin (level+edge), I2C, SPI, UART, CAN, 1-Wire, analog
 ─────────────────────────────────────────────────────────────────────
 devices      sensors, EEPROM/flash, SD card, LEDs, buttons, host pty,
              scripted models, fault injection
```

## Everything is a device

CPU cores, interrupt controllers, peripherals and external parts share
one object model. Each device has a type, a clock input, a reset
behaviour, save/restore support, and named **ports** that the board
description connects.

```c
typedef struct DeviceType {
    const char *name;                 /* "avr.atmega328p.twi", "bosch.bme280" */
    size_t      state_size;           /* all mutable state lives here */
    int  (*init)(Device *d, const DevConfig *cfg);
    void (*reset)(Device *d, ResetKind kind);   /* power-on, pin, watchdog, brown-out */
    void (*save)(const Device *d, StateWriter *w);
    int  (*load)(Device *d, StateReader *r);
    const PortDesc *ports;            /* irq out, pins, bus endpoints, clock in */
} DeviceType;
```

Rules:

- **All mutable state lives in `state_size`.** There are no statics.
  Save, load and multiple instances follow from this.
- **No host time, threads or randomness inside the simulation.** A
  device that needs noise takes a seeded PRNG from the machine.
- Device types are registered in a table at build time. Which ones are
  compiled in is a build option, like hxFAT's formats.

## Address spaces

This is the mechanism that makes Harvard and von Neumann machines the
same problem. A CPU core declares the spaces it uses. The chip
description fills each space with a map. The core never knows what is
at an address: it calls `space_read8(DATA, addr)`, and the map routes
the access.

| Core | Spaces |
|---|---|
| AVR | `PROGRAM` (16-bit words), `DATA` (registers, I/O, SRAM), `IO` (the 64 `IN`/`OUT` registers, aliased into `DATA` at 0x20), `EEPROM` (reached through the NVM controller) |
| 8051 (possible later) | `PROGRAM`, `DATA` (internal), `XDATA`, `SFR` |
| Cortex-M, RISC-V | `PROGRAM` only. Fetches and data share one map, which is all von Neumann means here. |

```c
typedef struct MapEntry {
    uint32_t base, size;
    enum { MAP_RAM, MAP_ROM, MAP_MMIO, MAP_UNMAPPED, MAP_RESERVED } kind;
    union {
        uint8_t *mem;                                   /* RAM / ROM */
        struct { Device *dev; const MmioOps *ops; } io; /* peripherals */
    };
    uint8_t  widths;        /* accesses allowed: bit0 = 8, bit1 = 16, bit2 = 32 */
} MapEntry;

typedef struct MmioOps {
    uint32_t (*read)(Device *d, uint32_t off, unsigned width, AccessCtx *ctx);
    void     (*write)(Device *d, uint32_t off, uint32_t val, unsigned width, AccessCtx *ctx);
} MmioOps;
```

- Addresses are always 32-bit and accesses carry a width, even on AVR.
  The API does not assume an 8-bit bus.
- **Aliasing**: one handler mapped into two spaces, or at two bases
  (AVR's I/O window, STM32 bit-band regions, the H7's AXI and AHB views
  of the same SRAM).
- **Fast path**: each space has a page table (256-byte pages). RAM and
  ROM pages hold direct pointers. Only MMIO pages dispatch through a
  handler. Instruction fetch keeps a cached pointer to the current page.
- **`AccessCtx`** says who is accessing: which CPU, fetch or data, DMA,
  or the debugger. Peripherals use it to tell debugger reads (no side
  effects: reading a UART data register from gdb must not pop the FIFO)
  from real ones.
- `MAP_UNMAPPED` raises the bus fault the core would raise (HardFault or
  BusFault on Cortex-M, ignored on AVR). `MAP_RESERVED` also logs a
  warning.

## CPU cores

```c
typedef struct CpuCoreType {
    DeviceType       base;
    const SpaceDesc *spaces;                         /* what must be mapped */
    int  (*execute)(Cpu *c, int64_t cycle_budget);   /* returns cycles used */
    void (*set_irq)(Cpu *c, int line, int level);    /* from the irq controller */
    /* the debugger contract: one GDB server serves every core */
    const RegDesc *regs;                             /* also generates GDB target XML */
    int  (*reg_read)(Cpu *c, int reg, uint64_t *val);
    int  (*reg_write)(Cpu *c, int reg, uint64_t val);
    int  (*disasm)(Cpu *c, uint32_t pc, char *buf, size_t n);
    void (*set_debug)(Cpu *c, const DebugHooks *h);  /* bkpt / step / watch callbacks */
} CpuCoreType;
```

### Variants are data

A family is one core whose behaviour is chosen by a variant record:

```c
static const AvrVariant avr_atmega328p = {
    .isa         = AVR_ISA_AVR5,       /* MUL, MOVW, JMP/CALL; no EIJMP, no SPM.Z+ */
    .pc_bits     = 14,
    .timing      = &avr_classic_cycles,/* AVRxt changes PUSH, LD, CALL… */
    .sp_width    = 16,
};
```

- **AVR**: AVR1, AVR2, AVR25, AVR3, AVR4, AVR5, AVR51, AVR6, XMEGA,
  AVRxt, AVRrc. These differ in instruction subset, PC width, RAMPx and
  EIND registers, and cycle tables.
- **ARM**: ARMv6-M (M0/M0+), v7-M (M3), v7E-M (M4/M7: DSP, optional FPU),
  v8-M baseline and mainline (M23/M33: TrustZone later). They differ in
  instruction subset, FPU, number of MPU regions, and priority bits.
- **RISC-V**: RV32I/E with M, C, A and Zicsr as flags, with interrupt
  controllers as separate devices. The existing RV32IMC interpreter in
  `src/vm/` is the starting point.

Instructions that a variant does not have trap the way that variant's
silicon does. Firmware built for the wrong core then fails as it would
on the bench.

Cycle timing is a **table owned by the variant**, not code in the
decoder. This lets exact AVR timing and approximate Cortex-M7 timing
share a scheduler.

### Interrupt controllers are devices

The core exposes IRQ input lines and an "exception entry" hook.
Priority, pending, masking and vector lookup live in a separate device:
the AVR fixed-priority vector table, the NVIC, or the PLIC/CLIC. This
keeps the AVR core from knowing about the NVIC, and the reverse.

## Time and scheduling

- **One virtual clock** counted in femtoseconds (64-bit, about 5 hours of
  simulated time before wrap). Each device converts using its own
  clock frequency.
- **Clock tree as devices.** Oscillators, PLLs, prescalers and gates
  form a graph described with the chip. Changing a prescaler in RCC
  retimes every device downstream. A gated peripheral ignores register
  writes and reads back 0, just as the silicon does.
- **Event queue.** Peripherals schedule what they know is coming ("TX
  shift complete in 86.8 µs", "TIM2 overflow at t") instead of ticking
  every cycle. Cancelling and rescheduling is cheap.
- **CPU execution.** Each CPU runs `execute()` up to the earlier of the
  next event and the end of the quantum, then the scheduler handles
  events and moves to the next CPU. MMIO writes that change timing
  (enabling a timer, say) end the current batch early so the event
  lands at the right cycle.
- **Multiple CPUs** (H745 M7 + M4, or several boards on one wire)
  interleave by quantum. A smaller quantum gives tighter cross-core
  ordering and runs slower. The quantum is configurable per machine.
- **Sleep.** `WFI` and `SLEEP` jump time to the next event. Idle
  firmware then costs nothing, and low-power designs run far faster
  than real time.
- **Accuracy levels**: *exact* (AVR, Cortex-M0: the datasheet cycle
  counts), *approximate* (M3/M4/M7: nominal cycles plus flash wait
  states, no pipeline or cache model), *fast* (one instruction = one
  tick, for functional tests).

## Peripherals

### Registers from vendor descriptions

Register layout comes from the vendor's machine-readable files: CMSIS
**SVD** for ARM parts, Microchip **ATDF** for AVR. A generator turns
them into C tables holding addresses, fields, reset values and access
types (read-only, write-1-to-clear, read-to-clear, write-only).
Behaviour is written by hand, against those tables:

```c
/* generated */
static const RegDesc stm32_usart_v2_regs[] = {
    { "SR",  0x00, 0x00C0, ACC_RC_W0 }, { "DR", 0x04, 0, ACC_RW }, …
};
/* hand-written */
static void usart_write(Device *d, uint32_t off, uint32_t v, unsigned w, AccessCtx *c);
```

Behaviour is shared across a family. One STM32 USART "v2" model covers
F1 through F4, and a v3 model covers L4, G4 and H7. Chips differ in
which instances exist and where they are mapped, which is chip data.

The generated files are output from vendor data, not copies of vendor
code. Check each vendor's licence terms before shipping them in the
tree; the generator can also run at build time from a user-supplied
file.

### What fidelity means here

Firmware notices these, so the models must get them right:

- Status-flag ordering and clearing sequences, such as TXE vs TC, and
  STM32 I2C's "read SR1 then SR2 to clear ADDR".
- 16-bit registers on 8-bit buses (the AVR TEMP latch: write high byte
  first, read low byte first).
- Interrupt flag timing relative to the event, and flags that set even
  when the interrupt is masked.
- DMA requests, transfer counts, half and complete flags, and
  circular mode.
- Clock gating and reset of peripherals through RCC/PRR.
- Errata, optionally, per chip revision.

### Honesty mode

A register or field with no behaviour model is marked `UNIMPL` in the
tables. Accessing it logs once with the PC and peripheral name, and
`--strict` turns that into a halt. A model's gaps are then visible
instead of showing up as silently wrong firmware.

## Wires

Peripherals do not talk to devices. They talk to **wires**, which carry
a protocol's transactions. Devices attach to the other end.

| Wire | Carries |
|---|---|
| pin | level (0/1/Z, pull-up or pull-down), edge events with timestamps |
| analog | a value in volts, sampled by ADCs |
| uart | bytes with baud rate, framing and parity; break; framing errors |
| i2c | start, address+R/W, data byte, ACK/NACK, repeated start, stop; clock stretching |
| spi | CS assert/deassert, full-duplex byte or word exchange, mode |
| can, 1-wire | frames / slots (later) |

A bit-banged I2C driver toggling GPIO pins drives an **i2c-over-pins
adapter**, which decodes edges into the same transactions. Devices
cannot tell the difference.

Wires carry timing, so a device can stretch the clock or answer late,
and a logic-analyser device can record any wire to a VCD file for
PulseView or GTKWave.

## Devices

- **Built-in models in C**: common sensors (BME280, MPU-6050, SHT3x,
  DS18B20), SPI NOR flash, I2C EEPROM, SD card over SPI (backed by an
  image file; hxFAT can format and check it), SSD1306 display, LEDs,
  buttons, rotary encoders.
- **Host bridges**: UART to a pty or TCP socket, a framebuffer device
  to a window or the existing TUI.
- **Scripted behaviour**: a model's *inputs* (temperature over time, a
  button press at t = 2 s, a NACK on the 5th transaction) come from a
  stimulus file of timed events:

  ```
  1.0s   temp.temperature = 20.0
  10.0s  temp.temperature = ramp(80.0, 5s)
  12.5s  i2c0.fault = nack_next(3)
  15.0s  sd0.remove
  ```

- **External models** for anything richer: a device can be proxied over
  a socket protocol to a process in any language (Python, a real
  sensor's recorded data, a co-simulation). This keeps third-party
  scripting runtimes out of the tree. The protocol is synchronous, at
  the device's own transaction boundaries, so determinism holds.

### Fault injection

Faults are first-class, because they are hard to produce on hardware:
stuck SDA, NACK on a given address or count, bit flips on a wire, a UART
framing error, sensor out-of-range or frozen, flash write failures and
wear-out, SD card removal mid-write, brown-out (a reset of kind
`BROWN_OUT` at a chosen time), watchdog expiry and clock failure (the
HSE fails and the clock security system kicks in).

## Machine description

Chips and boards are **data**, not code, so users can describe their
own boards without rebuilding. The format follows the existing `vm.cfg`
style and is read by the same in-tree parser.

A **chip** is a core variant, its address spaces, clock tree and
peripheral instances:

```toml
# chips/atmega328p.cfg
[core]
type    = "avr"
variant = "avr5"

[space.PROGRAM]
flash = { base = 0x0000, size = "32K", words = 16 }

[space.DATA]
regs  = { base = 0x0000, size = 0x20, map = "core.regs" }
io    = { base = 0x0020, size = 0xE0, alias = "IO" }
sram  = { base = 0x0100, size = "2K" }

[[peripheral]]
name = "twi0"
type = "avr.twi"
base = { DATA = 0xB8 }
irq  = 24
clock = "clkIO"
```

A **board** places chips and parts and wires them:

```toml
# boards/uno_bme280.cfg
[chip.u1]
type     = "atmega328p"
clock    = "16MHz"
firmware = "build/sketch.hex"

[device.temp]
type = "bosch.bme280"
bus  = "u1.twi0"
addr = 0x76

[device.led]
type = "led"

[[wire]]
from = "u1.PB5"
to   = "led.anode"

[device.console]
type = "host.pty"
uart = "u1.usart0"

stimulus = "tests/ramp.stim"
```

Firmware loads from ELF (symbols are used by the debugger and for
trace), Intel HEX or raw binary.

## Debug

### GDB remote serial protocol (first)

One server serves every core. It is built on the core's `RegDesc`
table, which also generates the target-description XML, so gdb learns
the register set without per-core code. It supports breakpoints
(software and hardware, with the number of hardware slots set by the
variant), watchpoints, single step, memory access (debugger-tagged, so
no side effects), `monitor` commands for the machine (reset kinds,
fault injection, save/load state), and reverse execution through
snapshots.

This covers gdb, VS Code (cortex-debug, native-debug), CLion, Ozone,
and avr-gdb with Microchip's tools.

### CMSIS-DAP (for Keil and IAR)

Keil µVision, IAR, pyOCD and OpenOCD all drive CMSIS-DAP probes
natively. Emulating one avoids any IDE-side driver. The emulator
implements the DAP command set (DAP_Info, SWJ, transfer and transfer
block, SWO) against a modelled SWD DP and MEM-AP, behind which sit the
CoreSight registers: DHCSR, DCRSR, DCRDR and DEMCR for halt and register
access, the FPB for breakpoints, DWT for watchpoints and the cycle
counter, and ITM for SWO printf. Modelling these registers means
firmware that uses DWT or ITM itself also works.

The IDE needs to see a USB device. Two ways to provide one:

1. **USB/IP** (Linux and Windows): the emulator exports a virtual
   CMSIS-DAP v2 (bulk) device. Software only.
2. **Bridge dongle**: a cheap USB microcontroller (an RP2040 board, for
   instance) enumerates as a CMSIS-DAP probe and forwards packets to the
   emulator over a serial port. To the IDE it is indistinguishable from
   a real probe.

**Rejected: Keil AGDI driver DLL.** It is Windows-only, loosely
documented, and works with one IDE only.

CMSIS-DAP and CoreSight are ARM-only. Keil does not target AVR at all
(its 8-bit product, C51, is for the 8051). AVR's own debug links
(debugWIRE, JTAG, UPDI) are a possible later addition. Until then, AVR
debugging is through GDB.

## Determinism, snapshots, trace

- A run is a function of (machine description, firmware, stimulus,
  seed). Host I/O devices (pty, socket models) are the only exception,
  and they can record their input to a stimulus file for exact replay.
- **Snapshots**: every device serialises its state, and memories are
  saved copy-on-write by page. Periodic snapshots give reverse
  step/continue in gdb.
- **Trace**: instruction trace (PC, symbol, cycles), MMIO trace (who
  touched which register, with field names from the tables), interrupt
  entry and exit, and wire traces to VCD.

## Testing

Tests run under hxci like the rest of the tree.

- **Core conformance**: per-instruction tests generated from the ISA
  description (flags, edge cases, cycle counts). Comparing against real
  silicon traces where possible: an Uno for AVR, the Nucleo-H745ZI-Q
  for Cortex-M7.
- **Peripheral tests**: small firmware images that exercise one
  peripheral and report over a semihosting or test-UART channel.
- **Ecosystem tests**: unmodified Arduino sketches and CubeMX example
  projects. Their serial output and wire traces must match golden files.
- **MicrogarbageOS itself**: boot the real Nucleo-H745ZI-Q image (both
  cores, intercore service channels) in CI with no hardware.

## Roadmap

1. **Framework + AVR (ATmega328P).** Device model, address spaces,
   scheduler with exact timing, AVR5 core, interrupt vector controller,
   GPIO, Timer0/1/2, USART, SPI, TWI, ADC, watchdog, GDB server, pin,
   UART and I2C wires, BME280 and LED models, stimulus files. Done when
   unmodified Arduino sketches (`Blink`, `Serial`, `Wire` reading a
   BME280) run and single-step in gdb.
2. **Second family early: Cortex-M0 (ARMv6-M)** on an STM32F0 or
   RP2040, with NVIC, SysTick, and the SVD generator. Done when the
   *same* BME280 model works unchanged behind STM32 I2C. This is the
   test of the abstractions, and it comes before they harden.
3. **ARMv7-M / v7E-M** (M3, M4, M7 with FPU), RCC clock tree, DMA,
   STM32H745 dual core. Done when the MicrogarbageOS board image boots.
4. **CMSIS-DAP and CoreSight**, USB/IP export, then the bridge dongle.
   Done when Keil µVision flashes, halts and steps an emulated board.
5. **RISC-V** (CH32V003, GD32VF103) from the existing RV32 interpreter.
6. Snapshots and reverse debugging, VCD, external-model protocol, more
   device models.

## Prior art

Studied for ideas only. Each one's licence is different from CC0, so
no code is taken from any of them.

- **MAME**: device tree, address spaces, machine configs, and a
  scheduler across multiple CPUs. This is the model for the framework's
  structure. Its machine configs are C++, where ours are data.
- **Renode** (Antmicro): the closest existing tool. It has peripheral
  and sensor models, multi-node simulation, GDB and test scripting. It
  is written in C#/.NET and is heavy, and its peripheral depth varies
  by part. It has no CMSIS-DAP front end.
- **simavr**: AVR peripheral modelling, a GDB stub and VCD output. It
  is AVR-only, with peripheral-to-device coupling.
- **QEMU / Unicorn**: fast CPU emulation, thin microcontroller
  peripherals.
- **Wokwi**: good device models, browser-based, closed source.
- **Keil µVision simulator**: what Keil users know. Its peripheral
  coverage is limited, and that gap is what this project targets.

## Open questions

- Its own repository, or an `emu/` tree here? It shares the config
  parser, hxci, hxFAT (SD images) and the RV32 interpreter.
- How to distribute SVD/ATDF-derived tables given vendor licence terms:
  ship generated files, or generate at build time from the user's copy?
- Granularity of the external-model protocol: per transaction (simple,
  slow) or per batch with timestamps (fast, more complex).
- Whether to model AVR debug links (debugWIRE, UPDI) so Microchip
  Studio and MPLAB X can attach, or leave AVR to GDB.
- Instruction-cache and flash-accelerator timing (ART on STM32): how
  much to model in "approximate" mode before it stops being worth it.
