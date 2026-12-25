/* ============================================================
 *  main.c — the M7's program: a heartbeat on LD1, Microgarbage OS's
 *  shell in a VM on the USB serial port (CN13, vmhost.h), and the
 *  board's command line (shell.h) on the UART (the ST-LINK's serial
 *  port), RTT, and CN13 when no guest has it.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "board.h"
#include "h745.h"
#include "rtt.h"
#include "shell.h"
#include "usb_cdc.h"
#include "vmhost.h"
#include "vm/host_platform.h"

#include <stdbool.h>
#include <stdio.h>

static const char *g_usb_error, *g_vm_error;

static void banner(void) {
    uint32_t idc = DBGMCU_IDC;
    const ClockInfo *clk = board_clock();
    printf("\nMicrogarbage OS on the Nucleo-H745ZI-Q\n");
    printf("Cortex-M7 at %u MHz (buses %u and %u MHz) from the %s, chip 0x%03x rev 0x%04x\n",
           (unsigned)(clk->sys_hz / 1000000u), (unsigned)(clk->ahb_hz / 1000000u),
           (unsigned)(clk->apb_hz / 1000000u), clk->hse ? "ST-LINK's 8 MHz" : "HSI",
           (unsigned)(idc & 0xFFFu), (unsigned)(idc >> 16));
    if (clk->error) printf("clock: staying on the HSI: %s\n", clk->error);
    if (g_usb_error) printf("usb: %s\n", g_usb_error);
    if (g_vm_error) printf("vm: %s\n", g_vm_error);
    if (!g_vm_error) printf("The OS shell runs on the USB serial port (CN13): help there for its commands.\n");
    printf("The board's own commands: help, once the OS shell exits (or on the ST-LINK's serial port and RTT).\n");
}

int main(void) {
    board_init();
    setvbuf(stdout, NULL, _IONBF, 0);
    g_usb_error = usb_cdc_init();
    g_vm_error = vmhost_init();
    banner();
    shell_prompt();

    bool     was_open = false;
    uint32_t next_beat = 0;
    for (;;) {
        /* A terminal that just opened the USB port missed the banner,
         * and gets the OS shell. One that comes back to a shell still
         * running gets its prompt at Enter. */
        bool open = usb_cdc_open();
        if (open && !was_open) {
            banner();
            if (vmhost_busy()) {
                printf("A guest is still running here: press Enter.\n");
            } else {
                const char *err = vmhost_start("shell");
                if (err) {
                    printf("vm: the OS shell didn't start: %s\n", err);
                    shell_prompt();
                }
            }
        }
        was_open = open;

        bool typed = false;
        int  c;
        /* While a guest runs, what's typed on CN13 is its input. */
        if (!vmhost_busy())
            while ((c = usb_cdc_getc()) >= 0) { shell_input(SHELL_USB, (char)c); typed = true; }
        while ((c = rtt_getc()) >= 0) { shell_input(SHELL_RTT, (char)c); typed = true; }
        while ((c = board_console_getc()) >= 0) { shell_input(SHELL_UART, (char)c); typed = true; }

        bool was_busy = vmhost_busy();
        if (vmhost_poll()) typed = true;
        if (was_busy && !vmhost_busy()) {
            printf("\nBack on the board's command line: vm shell for the OS shell.\n");
            shell_prompt();
        }

        uint32_t now = host_platform_monotonic_ms(NULL);
        if ((int32_t)(now - next_beat) >= 0) {
            board_led_toggle(LED_GREEN);
            next_beat = now + 500u;
        }
        /* Asleep only when nothing was typed and no VM ran. SysTick wakes
         * it every millisecond, USB at each packet, and the UART at each
         * byte. */
        if (!typed) __asm__ volatile("wfi");
    }
}
