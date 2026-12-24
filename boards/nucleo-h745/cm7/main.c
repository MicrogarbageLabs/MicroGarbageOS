/* ============================================================
 *  main.c — the M7's program: a heartbeat on LD1, and a command line
 *  (shell.h) on the USB serial port (CN13), the UART (the ST-LINK's
 *  serial port) and RTT.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "board.h"
#include "h745.h"
#include "rtt.h"
#include "shell.h"
#include "usb_cdc.h"
#include "vm/host_platform.h"

#include <stdbool.h>
#include <stdio.h>

static const char *g_usb_error;

static void banner(void) {
    uint32_t idc = DBGMCU_IDC;
    const ClockInfo *clk = board_clock();
    printf("\nMicrogarbage OS on the Nucleo-H745ZI-Q\n");
    printf("Cortex-M7 at %u MHz (buses %u and %u MHz), chip 0x%03x rev 0x%04x\n",
           (unsigned)(clk->sys_hz / 1000000u), (unsigned)(clk->ahb_hz / 1000000u),
           (unsigned)(clk->apb_hz / 1000000u), (unsigned)(idc & 0xFFFu), (unsigned)(idc >> 16));
    if (clk->error) printf("clock: staying on the HSI: %s\n", clk->error);
    if (g_usb_error) printf("usb: %s\n", g_usb_error);
    printf("Type help for the commands.\n");
}

int main(void) {
    board_init();
    setvbuf(stdout, NULL, _IONBF, 0);
    g_usb_error = usb_cdc_init();
    banner();
    shell_prompt();

    bool     was_open = false;
    uint32_t next_beat = 0;
    for (;;) {
        /* A terminal that just opened the USB port missed the banner. */
        bool open = usb_cdc_open();
        if (open && !was_open) {
            banner();
            shell_prompt();
        }
        was_open = open;

        bool typed = false;
        int  c;
        while ((c = usb_cdc_getc()) >= 0) { shell_input((char)c); typed = true; }
        while ((c = rtt_getc()) >= 0) { shell_input((char)c); typed = true; }
        while ((c = board_console_getc()) >= 0) { shell_input((char)c); typed = true; }

        uint32_t now = host_platform_monotonic_ms(NULL);
        if ((int32_t)(now - next_beat) >= 0) {
            board_led_toggle(LED_GREEN);
            next_beat = now + 500u;
        }
        /* SysTick wakes it every millisecond, USB at each packet, and the
         * UART at each byte. */
        if (!typed) __asm__ volatile("wfi");
    }
}
