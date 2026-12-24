/* ============================================================
 *  fire.h — the shell's fire demo (examples/05_shell's fire.c) drawn
 *  straight onto the USB serial port, since the board can't run guests
 *  yet. It fills the terminal, and the status line shows how long each
 *  frame took to work out: a stress test for the M7.
 *
 *  Drag with a mouse button held: slowly to burn, fast to cut. f takes
 *  the 50 fps cap off and puts it back, q or Esc quits.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef BOARD_FIRE_H
#define BOARD_FIRE_H

/* Runs until q, Esc, or the terminal closing the port. NULL, or why it
 * couldn't start. */
const char *fire_run(void);

#endif /* BOARD_FIRE_H */
