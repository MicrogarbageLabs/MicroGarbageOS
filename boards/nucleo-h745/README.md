# Nucleo-H745ZI-Q

Microgarbage OS's first board: an STM32H745, with a Cortex-M7 (480 MHz,
64 KB ITCM, 128 KB DTCM) and a Cortex-M4 (240 MHz) sharing 2 MB of flash
and about 1 MB of RAM. The plan splits them as
[docs/intercore-channel.md](../../docs/intercore-channel.md) describes:
the VMs and trashfs on the M7, and the peripherals (USB, Ethernet,
audio) on the M4.

## What runs so far

`cm7/` is the M7's first program. It blinks the green LED (LD1) and
prints a line every half second, on the console and over RTT:

```
Microgarbage OS on the Nucleo-H745ZI-Q
Cortex-M7 at 400 MHz (buses 200 and 100 MHz), chip 0x450 rev 0x2003
blink 1 at 9 ms
blink 2 at 511 ms
```

- **No CubeMX or ST HAL:** about 430 lines in all, comments aside: startup
  code, a linker script, and the registers it uses (`common/h745.h`).
- **Clock:** the M7 at 400 MHz, AXI and AHB (and the M4) at 200, APB at
  100, from PLL1 fed by the 64 MHz internal oscillator (`cm7/clock.c`).
  The Nucleo's 8 MHz HSE comes from the onboard ST-LINK, so it isn't
  there when that isn't running. The instruction cache is on.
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
- **Memory:** code in flash bank 1, data and the stack in DTCM, the heap in
  AXI SRAM (`cm7/h745_cm7.ld`).
- **The platform layer:** SysTick counts milliseconds, at the core's clock, for
  `host_platform_monotonic_ms`, and `host_platform_sleep_ms` sleeps with
  WFI (`cm7/board.c`).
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

**The console** is USART3 at 115200 8N1, on PD8 (TX) and PD9 (RX). That's
the onboard ST-LINK's virtual COM port (`/dev/ttyACM0`; your user must
be in `dialout`), or a USB-serial adapter on those pins.

**RTT** shows the same output through any ST-LINK, serial port or not.
The program writes into a buffer in RAM, and OpenOCD reads it while the
program runs:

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
cm7/                 the M7's program: startup, clocks, board, newlib's syscalls, main, linker script
```
