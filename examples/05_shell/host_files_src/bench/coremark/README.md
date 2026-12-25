# CoreMark

EEMBC's CoreMark (https://github.com/eembc/coremark, commit 96a71e4),
under its licence in LICENSE.md: the Apache License 2.0, and EEMBC's
terms for the CoreMark name.

The benchmark's own files are unchanged: `core_list_join.c`,
`core_main.c`, `core_matrix.c`, `core_state.c`, `core_util.c` and
`coremark.h`. The port to a Microgarbage OS guest is the rest:

- `core_portme.h`, `core_portme.c`: from CoreMark's barebones port. The
  timer is the VM's tick counter, and the build is hard-float
  (rv32imfdc), so the time and CoreMark/s are computed in double.
- `ee_printf.c`, `cvt.c`: the barebones port's printf, with
  `uart_send_char` writing a line at a time to the VM's standard output.
  `cvt.c` uses `modf` from the guest's math library
  (`examples/common/guest/mg_math.c`).

apps.hxproj builds it as `coremark.elf`. A valid CoreMark run lasts at
least 10 seconds, and CoreMark picks its iteration count to make it so.
