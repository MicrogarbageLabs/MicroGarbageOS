/* ============================================================
 *  rtt.h — console output to a debugger through RAM (SEGGER's RTT
 *  layout), so a probe with no serial port still shows it.
 *
 *  The program writes into a ring buffer in RAM; the debugger finds
 *  the control block by its ID string and reads the ring while the
 *  program runs, without stopping it. OpenOCD:
 *    rtt setup 0x20000000 0x20000 "SEGGER RTT"
 *    rtt start
 *    rtt server start 9090 0        (then connect to port 9090)
 *  With no debugger attached, writes past a full buffer are dropped.
 *  What the debugger sends (typed into that port) comes back through
 *  rtt_getc.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef BOARD_RTT_H
#define BOARD_RTT_H

#include <stddef.h>

void rtt_init(void);
void rtt_write(const char *data, size_t len);
int rtt_getc(void);                        /* a byte from the debugger, or -1 */

#endif /* BOARD_RTT_H */
