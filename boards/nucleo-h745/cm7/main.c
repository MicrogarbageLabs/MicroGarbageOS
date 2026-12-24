/* ============================================================
 *  main.c — the M7's first program: blink LD1 and print a line every
 *  half second, on the console and over RTT.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "board.h"
#include "h745.h"
#include "vm/host_platform.h"

#include <stdio.h>

int main(void) {
    board_init();
    setvbuf(stdout, NULL, _IONBF, 0);

    uint32_t idc = DBGMCU_IDC;
    const ClockInfo *clk = board_clock();
    printf("\nMicrogarbage OS on the Nucleo-H745ZI-Q\n");
    printf("Cortex-M7 at %u MHz (buses %u and %u MHz), chip 0x%03x rev 0x%04x\n",
           (unsigned)(clk->sys_hz / 1000000u), (unsigned)(clk->ahb_hz / 1000000u),
           (unsigned)(clk->apb_hz / 1000000u), (unsigned)(idc & 0xFFFu), (unsigned)(idc >> 16));
    if (clk->error) printf("clock: staying on the HSI: %s\n", clk->error);

    for (unsigned n = 1;; n++) {
        board_led_toggle(LED_GREEN);
        printf("blink %u at %u ms\n", n, (unsigned)host_platform_monotonic_ms(NULL));
        host_platform_sleep_ms(500);
    }
}
