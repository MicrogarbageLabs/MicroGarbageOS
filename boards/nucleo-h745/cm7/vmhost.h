/* ============================================================
 *  vmhost.h — Microgarbage OS's VMs on the M7: the VM system, its
 *  services (console, files, platform, TUI), the disks (/td0, a RAM
 *  disk; /host, the programs built into the firmware, copied to a
 *  second), and the guests (guests.h): the OS shell, and the programs.
 *
 *  Cooperative: the main loop calls vmhost_poll, which steps the VMs
 *  for a slice of time and returns. The guests' console is the USB
 *  serial port (vm_console.h). Their memory is in AXI SRAM.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef BOARD_VMHOST_H
#define BOARD_VMHOST_H

#include <stdbool.h>

/* The VM system and its services. NULL, or why it couldn't. */
const char *vmhost_init(void);

/* Starts a guest built into the firmware, by name: "shell" (the OS
 * shell), or a program ("snake", or "snake.elf"). NULL, or why it
 * couldn't. */
const char *vmhost_start(const char *name);

/* The names of the built-in guests: "shell|car|count|...". */
const char *vmhost_guests(void);

/* Steps the VMs for up to about a millisecond. True if any ran. */
bool vmhost_poll(void);

/* Whether any VM is loaded and not yet halted. */
bool vmhost_busy(void);

/* Prints the memory: the regions, the VM system's slabs and the disks. */
void vmhost_print_memory(void);

#endif /* BOARD_VMHOST_H */
