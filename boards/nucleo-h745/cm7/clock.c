/* ============================================================
 *  clock.c — see clock.h. The order follows ST's reference manual
 *  (RM0399): supply, then voltage scale, then flash wait states and
 *  bus prescalers, then the PLL, then the switch.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "clock.h"
#include "h745.h"

#include <stdbool.h>

/* Waits for a ready bit, but not for ever: a bit that never comes means
 * staying on the HSI, not a hang. */
static bool wait_for(volatile uint32_t *reg, uint32_t mask, uint32_t want) {
    for (uint32_t i = 0; i < 1000000u; i++)
        if ((*reg & mask) == want) return true;
    return false;
}

/* The M7's caches, 16 KB each, are off after reset. With both on, flash
 * and AXI SRAM run near the speed of the TCMs: the VMs' code and memory
 * are in those. The data cache's lines hold whatever was there at reset,
 * so each is invalidated first, set by set and way by way. Nothing
 * here needs cache maintenance yet: TCM isn't cached, and USB moves its
 * packets through FIFOs with the CPU (no DMA). A DMA buffer in cached
 * SRAM, or SRAM the M4 shares, will need it, or an MPU region that
 * isn't cached. */
static void caches_on(void) {
    __asm__ volatile("dsb\n isb" ::: "memory");
    SCB_ICIALLU = 0;
    SCB_CSSELR = 0;
    __asm__ volatile("dsb" ::: "memory");
    uint32_t ccsidr = SCB_CCSIDR;
    uint32_t sets = ((ccsidr >> 13) & 0x7FFFu) + 1u, ways = ((ccsidr >> 3) & 0x3FFu) + 1u;
    for (uint32_t set = 0; set < sets; set++)
        for (uint32_t way = 0; way < ways; way++)
            SCB_DCISW = (set << 5) | (way << 30);
    __asm__ volatile("dsb\n isb" ::: "memory");
    SCB_CCR |= SCB_CCR_IC | SCB_CCR_DC;
    __asm__ volatile("dsb\n isb" ::: "memory");
}

ClockInfo clock_init(void) {
    ClockInfo c = { H745_HSI_HZ, H745_HSI_HZ, H745_HSI_HZ, 0, false, false };
    caches_on();

    /* 1. The supply: direct SMPS, as the board is wired. CR3 takes one
     * write after power-on; if something else was written first, the write
     * doesn't take, and going faster isn't safe. */
    if ((PWR_CR3 & PWR_CR3_SUPPLY_MASK) != PWR_CR3_SMPSEN) {
        PWR_CR3 = (PWR_CR3 & ~PWR_CR3_SUPPLY_MASK) | PWR_CR3_SMPSEN;
        if ((PWR_CR3 & PWR_CR3_SUPPLY_MASK) != PWR_CR3_SMPSEN) {
            c.error = "the supply was set to something other than direct SMPS since power-on";
            return c;
        }
    }
    if (!wait_for(&PWR_CSR1, PWR_CSR1_ACTVOSRDY, PWR_CSR1_ACTVOSRDY)) {
        c.error = "the supply never became ready (ACTVOSRDY)";
        return c;
    }

    /* 2. Voltage scale 1: the top one direct SMPS allows. */
    PWR_D3CR = (PWR_D3CR & ~(3u << 14)) | (3u << 14);
    if (!wait_for(&PWR_D3CR, PWR_D3CR_VOSRDY, PWR_D3CR_VOSRDY)) {
        c.error = "the core voltage never reached VOS1 (VOSRDY)";
        return c;
    }

    /* 3. Flash: 2 wait states and WRHIGHFREQ 2, for a 200 MHz AXI clock at
     * VOS1. Also right for the 64 MHz HSI meanwhile. */
    FLASH_ACR = (FLASH_ACR & ~0x3Fu) | 2u | (2u << 4);
    if ((FLASH_ACR & 0x3Fu) != (2u | (2u << 4))) {
        c.error = "the flash didn't take its wait states";
        return c;
    }

    /* 4. Bus prescalers, before the clock rises: the M7 undivided (D1CPRE
     * /1), AXI and AHB /2 (HPRE), each APB /2 more. */
    RCC_D1CFGR = (8u << 0) | (4u << 4);     /* HPRE /2, D1PPRE /2, D1CPRE /1 */
    RCC_D2CFGR = (4u << 4) | (4u << 8);     /* D2PPRE1 /2, D2PPRE2 /2 */
    RCC_D3CFGR = (4u << 4);                 /* D3PPRE /2 */
    c.ahb_hz = H745_HSI_HZ / 2;             /* until the switch, on the HSI */
    c.apb_hz = H745_HSI_HZ / 4;

    /* 5. The PLLs' input. The Nucleo feeds PH0 the onboard ST-LINK's
     * 8 MHz clock output (UM2408 7.9.1), from its crystal: that, when the
     * ST-LINK is powered, or else the HSI. The HSE also gives USB an exact
     * 48 MHz from PLL3; on the HSI, USB has the HSI48. */
    RCC_CR = (RCC_CR & ~RCC_CR_HSEON) | RCC_CR_HSEBYP;
    RCC_CR |= RCC_CR_HSEON;
    c.hse = wait_for(&RCC_CR, RCC_CR_HSERDY, RCC_CR_HSERDY);
    if (!c.hse) RCC_CR &= ~(RCC_CR_HSEON | RCC_CR_HSEBYP);

    /* PLL1, for the system clock: an 800 MHz VCO (the wide one, 192-960),
     * / P 2 = 400 MHz. From the HSE: 8 MHz / M 2 = 4 MHz in (the 4-8 MHz
     * range), x N 200. From the HSI: 64 MHz / M 4 = 16 MHz (8-16), x N 50.
     * PLLCKSELR's source is shared by every PLL. */
    if (c.hse) {
        RCC_PLLCKSELR = (RCC_PLLCKSELR & ~(3u | (0x3Fu << 4) | (0x3Fu << 20)))
                      | (2u << 0) | (2u << 4) | (2u << 20);
        RCC_PLLCFGR = (RCC_PLLCFGR & ~(0xFu | (0xFu << 8) | (7u << 16) | (7u << 22)))
                    | (2u << 2) | (2u << 10) | (1u << 16) | (1u << 23);
        RCC_PLL1DIVR = (200u - 1u) | ((2u - 1u) << 9) | ((4u - 1u) << 16) | ((2u - 1u) << 24);
        /* PLL3: 4 MHz x N 72 = 288 MHz (wide VCO), / Q 6 = 48 MHz for USB. */
        RCC_PLL3DIVR = (72u - 1u) | ((2u - 1u) << 9) | ((6u - 1u) << 16) | ((2u - 1u) << 24);
        RCC_CR |= RCC_CR_PLL3ON;
        c.usb48 = wait_for(&RCC_CR, RCC_CR_PLL3RDY, RCC_CR_PLL3RDY);
    } else {
        RCC_PLLCKSELR = (RCC_PLLCKSELR & ~(3u | (0x3Fu << 4))) | (0u << 0) | (4u << 4);
        RCC_PLLCFGR = (RCC_PLLCFGR & ~(0xFu | (7u << 16))) | (3u << 2) | (1u << 16);
        RCC_PLL1DIVR = (50u - 1u) | ((2u - 1u) << 9) | ((4u - 1u) << 16) | ((2u - 1u) << 24);
    }
    RCC_CR |= RCC_CR_PLL1ON;
    if (!wait_for(&RCC_CR, RCC_CR_PLL1RDY, RCC_CR_PLL1RDY)) {
        c.error = "PLL1 never locked";
        return c;
    }

    /* 6. The switch. */
    RCC_CFGR = (RCC_CFGR & ~7u) | 3u;
    if (!wait_for(&RCC_CFGR, 7u << 3, 3u << 3)) {
        c.error = "the system clock didn't switch to PLL1";
        return c;
    }

    c.sys_hz = 400000000u;
    c.ahb_hz = 200000000u;
    c.apb_hz = 100000000u;
    return c;
}
