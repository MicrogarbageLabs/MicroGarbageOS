/* ============================================================
 *  clock.h — the M7's clocks: 400 MHz from the PLL.
 *
 *  This board is wired for direct SMPS supply (the SMPS powers the
 *  core, the LDO off), so the top voltage scale it allows is VOS1, and
 *  VOS1's top speed is 400 MHz. 480 MHz needs VOS0, which needs the LDO:
 *  a change to the board's solder bridges first (ST's UM2408), then the
 *  supply set to match here.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef BOARD_CLOCK_H
#define BOARD_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t    sys_hz;     /* the M7 (and SysTick) */
    uint32_t    ahb_hz;     /* AXI and AHB buses, and the M4 */
    uint32_t    apb_hz;     /* APB1 to APB4: USART3's kernel clock */
    const char *error;      /* why it stayed on the HSI, or NULL */
    bool        hse;        /* PLLs from the ST-LINK's 8 MHz, not the HSI */
    bool        usb48;      /* PLL3 Q gives USB a 48 MHz from the HSE */
} ClockInfo;

/* Direct SMPS, VOS1, the flash's wait states, PLL1 from the HSI, then the
 * switch: the M7 at 400 MHz, AXI and AHB at 200, APB at 100. If a step
 * fails (a ready bit that never comes, or a supply already set otherwise
 * since power-on), it stops there and the clocks stay on the 64 MHz HSI.
 * Also turns on the M7's caches, instruction and data. */
ClockInfo clock_init(void);

#endif /* BOARD_CLOCK_H */
