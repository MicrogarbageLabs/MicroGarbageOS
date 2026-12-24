/* ============================================================
 *  shell.h — a small command line for the board, on whatever console
 *  the bytes come from (the USB serial port, or RTT). Type help.
 *
 *  Not Microgarbage OS's shell yet: that runs in a VM, and the VMs
 *  aren't on the board yet. This one runs board commands.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef BOARD_SHELL_H
#define BOARD_SHELL_H

void shell_prompt(void);
void shell_input(char c);          /* one typed byte: echoes it, runs a line at Enter */

#endif /* BOARD_SHELL_H */
