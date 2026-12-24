# Nucleo-H745ZI-Q

Microgarbage OS's first board: an STM32H745, with a Cortex-M7 (480 MHz,
64 KB ITCM, 128 KB DTCM) and a Cortex-M4 (240 MHz) sharing 2 MB of flash
and about 1 MB of RAM. The plan splits them as
[docs/intercore-channel.md](../../docs/intercore-channel.md) describes:
the VMs and trashfs on the M7, and the peripherals (USB, Ethernet,
audio) on the M4.

## What runs so far

`cm7/` is the M7's program. The green LED (LD1) blinks as a heartbeat,
and there's a command line on three consoles: the onboard ST-LINK's
serial port (CN1), the board's own USB port (CN13), and RTT:

```
Microgarbage OS on the Nucleo-H745ZI-Q
Cortex-M7 at 400 MHz (buses 200 and 100 MHz), chip 0x450 rev 0x2003
Type help for the commands.
> info
STM32H745, chip 0x450 rev 0x2003, unique ID 003300413332510331303836
Cortex-M7 at 400 MHz, buses 200 and 100 MHz
up 16.376 s
> led red on
```

The commands: `help`, `info`, `led green|yellow|red on|off|toggle`,
`usb` (the link's state) and `reset`. It's a board shell, not
Microgarbage OS's own: that runs in a VM, and the VMs aren't on the
board yet.

- **No CubeMX or ST HAL:** about 1000 lines in all, comments aside:
  startup code, a linker script, a USB driver, and the registers it uses
  (`common/h745.h`).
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
- **USB:** a CDC ACM serial device (`cm7/usb_cdc.c`), full speed, on
  the USB2 OTG_FS core and its internal PHY, which CN13 is wired to.
  Its 48 MHz is the HSI48, which the CRS trims to the host's
  start-of-frame packets, so it needs no crystal. The USB ID is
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

On Linux your user needs access to the port: the desktop usually grants
it to whoever is logged in, and otherwise being in `dialout` does.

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
cm7/                 the M7's program: startup, clocks, board, USB serial, shell, newlib's syscalls, main, linker script
```
