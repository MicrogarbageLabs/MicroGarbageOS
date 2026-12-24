/* ============================================================
 *  board.h — the Nucleo-H745ZI-Q's LEDs and console, for the M7.
 *
 *  LD1 green PB0, LD2 yellow PE1, LD3 red PB14. The console is USART3
 *  on PD8 (TX) and PD9 (RX), 115200 8N1: the onboard ST-LINK's virtual
 *  COM port, or a USB-serial adapter on those pins. Everything written
 *  to it also goes to RTT (rtt.h), for a probe with no serial port,
 *  and to the USB serial port on CN13 (usb_cdc.h) while a terminal has
 *  it open.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef BOARD_H
#define BOARD_H

#include "clock.h"

#include <stddef.h>
#include <stdint.h>

enum { LED_GREEN, LED_YELLOW, LED_RED };

void board_init(void);                     /* clocks (clock.h), LEDs, SysTick, console */
const ClockInfo *board_clock(void);        /* what board_init set the clocks to */
void board_led(int led, int on);
void board_led_toggle(int led);
void board_console_write(const char *data, size_t len);
int board_console_getc(void);              /* a byte typed on the UART, or -1 */
void USART3_IRQHandler(void);
void board_fault_blink(void);              /* never returns */
void board_pin_af(int port, int pin, uint32_t af);   /* a pin to an alternate function */

#endif /* BOARD_H */
