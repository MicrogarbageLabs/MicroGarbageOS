/* ============================================================
 *  vm_console.h — the guests' console on the USB serial port (CN13):
 *  a VmHostTransport (vm/vm_host_transport.h) over usb_cdc.h.
 *
 *  Output turns a lone \n into \r\n, as a terminal wants, and waits for room
 *  in the USB buffer rather than dropping bytes, for up to 50 ms at a
 *  time, so a full-screen guest's frames arrive whole. Nothing waits
 *  while no terminal has the port open: the bytes are dropped.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef BOARD_VM_CONSOLE_H
#define BOARD_VM_CONSOLE_H

#include "vm/vm_host_transport.h"

VmHostTransport *vm_console_usb(void);

#endif /* BOARD_VM_CONSOLE_H */
