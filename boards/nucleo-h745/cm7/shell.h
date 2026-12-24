/* ============================================================
 *  shell.h — a small command line for the board, on whatever console
 *  the bytes come from (the USB serial port, the UART, or RTT). Type help.
 *
 *  Not Microgarbage OS's shell yet: that runs in a VM, and the VMs
 *  aren't on the board yet. This one runs board commands.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef BOARD_SHELL_H
#define BOARD_SHELL_H

typedef enum { SHELL_USB, SHELL_RTT, SHELL_UART } ShellConsole;

void shell_prompt(void);
/* One typed byte, and the console it came from: echoes it, and runs the
 * line at Enter. Commands that draw on one console (fire) use the one
 * the line was typed on. */
void shell_input(ShellConsole from, char c);

#endif /* BOARD_SHELL_H */
