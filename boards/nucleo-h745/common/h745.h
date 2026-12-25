/* ============================================================
 *  h745.h — the STM32H745 registers the board code uses, and no more.
 *
 *  Addresses from ST's reference manual (RM0399). Only what this
 *  board's code touches is here; it grows as the port does.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef H745_H
#define H745_H

#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))

/* ---- RCC (reset and clock control) ---------------------------------- */
#define RCC_BASE        0x58024400u
#define RCC_CR          REG32(RCC_BASE + 0x000u)
#define RCC_CFGR        REG32(RCC_BASE + 0x010u)   /* SW [2:0], SWS [5:3] */
#define RCC_D1CFGR      REG32(RCC_BASE + 0x018u)   /* HPRE [3:0], D1PPRE [6:4], D1CPRE [11:8] */
#define RCC_D2CFGR      REG32(RCC_BASE + 0x01Cu)   /* D2PPRE1 [6:4], D2PPRE2 [10:8] */
#define RCC_D3CFGR      REG32(RCC_BASE + 0x020u)   /* D3PPRE [6:4] */
#define RCC_PLLCKSELR   REG32(RCC_BASE + 0x028u)   /* PLLSRC [1:0], DIVM1 [9:4] */
#define RCC_PLLCFGR     REG32(RCC_BASE + 0x02Cu)
#define RCC_PLL3DIVR    REG32(RCC_BASE + 0x040u)   /* like PLL1DIVR */
#define RCC_PLL1DIVR    REG32(RCC_BASE + 0x030u)   /* DIVN1-1 [8:0], DIVP1-1 [15:9], DIVQ1-1 [22:16], DIVR1-1 [30:24] */
#define RCC_D2CCIP2R    REG32(RCC_BASE + 0x054u)   /* USBSEL [21:20]: 11 the HSI48 */
#define RCC_AHB1ENR     REG32(RCC_BASE + 0x0D8u)
#define RCC_AHB1LPENR   REG32(RCC_BASE + 0x100u)   /* clocks kept on while the CPU sleeps */
#define RCC_C1_AHB1LPENR REG32(RCC_BASE + 0x170u)  /* the same, for the M7 (CPU1) */
#define RCC_AHB1LPENR_USB2ULPI (1u << 28)          /* USB2's external-PHY clock, on after reset */
#define RCC_AHB2ENR     REG32(RCC_BASE + 0x0DCu)
#define RCC_AHB2ENR_SRAM123 (7u << 29)             /* D2's SRAM1, SRAM2 and SRAM3 */
#define RCC_AHB4ENR     REG32(RCC_BASE + 0x0E0u)   /* bit n: GPIO port n (A = 0) */
#define RCC_APB1LENR    REG32(RCC_BASE + 0x0E8u)
#define RCC_APB1HENR    REG32(RCC_BASE + 0x0ECu)
#define RCC_AHB1ENR_USB2OTGFSEN (1u << 27)
#define RCC_APB1LENR_USART3EN (1u << 18)
#define RCC_APB1HENR_CRSEN (1u << 1)
#define RCC_CR_HSI48ON  (1u << 12)
#define RCC_CR_HSI48RDY (1u << 13)
#define RCC_CR_HSEON    (1u << 16)
#define RCC_CR_HSERDY   (1u << 17)
#define RCC_CR_HSEBYP   (1u << 18)              /* a clock in on PH0, not a crystal */
#define RCC_CR_PLL1ON   (1u << 24)
#define RCC_CR_PLL3ON   (1u << 28)
#define RCC_CR_PLL3RDY  (1u << 29)
#define RCC_CR_PLL1RDY  (1u << 25)

/* ---- CRS: trims the HSI48 to the USB host's start-of-frame ---------- */
#define CRS_BASE        0x40008400u
#define CRS_CR          REG32(CRS_BASE + 0x0u)     /* CEN [5], AUTOTRIMEN [6] */
#define CRS_CFGR        REG32(CRS_BASE + 0x4u)     /* SYNCSRC [29:28]: 11 USB2's SOF */
#define CRS_ISR         REG32(CRS_BASE + 0x8u)     /* SYNCOKF [0], SYNCWARNF [1], ERRF [2] */
#define CRS_CR_CEN      (1u << 5)
#define CRS_CR_AUTOTRIMEN (1u << 6)

/* ---- PWR (power control) ------------------------------------------------ */
#define PWR_BASE        0x58024800u
#define PWR_CSR1        REG32(PWR_BASE + 0x04u)
#define PWR_CR3         REG32(PWR_BASE + 0x0Cu)
#define PWR_D3CR        REG32(PWR_BASE + 0x18u)    /* VOS [15:14]: 01 VOS3, 10 VOS2, 11 VOS1 */
#define PWR_CSR1_ACTVOSRDY (1u << 13)
#define PWR_D3CR_VOSRDY (1u << 13)
/* The supply configuration in CR3: BYPASS, LDOEN, SMPSEN, SMPSEXTHP,
 * SMPSLEVEL. It can be written once after a power-on reset, and must
 * match how the board is wired. */
#define PWR_CR3_SUPPLY_MASK 0x3Fu
#define PWR_CR3_SMPSEN  (1u << 2)
/* The rest of CR3 can be written any time: the USB transceiver's 3.3 V
 * detector. The Nucleo feeds VDD33USB from its 3.3 V, so the USB
 * regulator stays off. */
#define PWR_CR3_USB33DEN (1u << 24)
#define PWR_CR3_USB33RDY (1u << 26)

/* ---- Flash interface ------------------------------------------------------ */
#define FLASH_ACR       REG32(0x52002000u)          /* LATENCY [3:0], WRHIGHFREQ [5:4] */

/* ---- GPIO ------------------------------------------------------------ */
enum { PORT_A, PORT_B, PORT_C, PORT_D, PORT_E, PORT_F, PORT_G, PORT_H };
#define GPIO_BASE(port) (0x58020000u + 0x400u * (uint32_t)(port))
#define GPIO_MODER(p)   REG32(GPIO_BASE(p) + 0x00u)
#define GPIO_OSPEEDR(p) REG32(GPIO_BASE(p) + 0x08u)
#define GPIO_ODR(p)     REG32(GPIO_BASE(p) + 0x14u)
#define GPIO_BSRR(p)    REG32(GPIO_BASE(p) + 0x18u)
#define GPIO_AFRL(p)    REG32(GPIO_BASE(p) + 0x20u)
#define GPIO_AFRH(p)    REG32(GPIO_BASE(p) + 0x24u)
enum { GPIO_MODE_INPUT, GPIO_MODE_OUTPUT, GPIO_MODE_AF, GPIO_MODE_ANALOG };

/* ---- USART3 (the ST-LINK's virtual COM port on the Nucleo) ------------ */
#define USART3_BASE     0x40004800u
#define USART3_CR1      REG32(USART3_BASE + 0x00u)
#define USART3_BRR      REG32(USART3_BASE + 0x0Cu)
#define USART3_ISR      REG32(USART3_BASE + 0x1Cu)
#define USART3_ICR      REG32(USART3_BASE + 0x20u)
#define USART3_RDR      REG32(USART3_BASE + 0x24u)
#define USART3_TDR      REG32(USART3_BASE + 0x28u)
#define USART_CR1_UE    (1u << 0)
#define USART_CR1_RE    (1u << 2)
#define USART_CR1_TE    (1u << 3)
#define USART_CR1_RXNEIE (1u << 5)
#define USART_ISR_ORE   (1u << 3)             /* overrun; cleared through ICR */
#define USART_ISR_RXNE  (1u << 5)
#define USART_ISR_TXE   (1u << 7)

/* ---- USB2 OTG_FS: the user USB port (CN13), PA11 DM and PA12 DP --------
 * Synopsys's OTG core in device mode, with its internal full-speed PHY. */
#define OTG_BASE        0x40080000u
#define OTG_GOTGCTL     REG32(OTG_BASE + 0x000u)   /* BVALOEN [6], BVALOVAL [7] */
#define OTG_GAHBCFG     REG32(OTG_BASE + 0x008u)   /* GINT [0]: the interrupt line */
#define OTG_GUSBCFG     REG32(OTG_BASE + 0x00Cu)   /* PHYSEL [6], TRDT [13:10], FDMOD [30] */
#define OTG_GRSTCTL     REG32(OTG_BASE + 0x010u)
#define OTG_GINTSTS     REG32(OTG_BASE + 0x014u)
#define OTG_GINTMSK     REG32(OTG_BASE + 0x018u)
#define OTG_GRXSTSP     REG32(OTG_BASE + 0x020u)   /* EPNUM [3:0], BCNT [14:4], PKTSTS [20:17] */
#define OTG_GRXFSIZ     REG32(OTG_BASE + 0x024u)
#define OTG_DIEPTXF0    REG32(OTG_BASE + 0x028u)   /* start [15:0], depth [31:16], in words */
#define OTG_GCCFG       REG32(OTG_BASE + 0x038u)   /* PWRDWN [16], VBDEN [21] */
#define OTG_DIEPTXF(n)  REG32(OTG_BASE + 0x104u + 4u * ((uint32_t)(n) - 1u))
#define OTG_DCFG        REG32(OTG_BASE + 0x800u)   /* DSPD [1:0], DAD [10:4] */
#define OTG_DCTL        REG32(OTG_BASE + 0x804u)   /* SDIS [1], CGINAK [8] */
#define OTG_DIEPMSK     REG32(OTG_BASE + 0x810u)
#define OTG_DOEPMSK     REG32(OTG_BASE + 0x814u)
#define OTG_DAINT       REG32(OTG_BASE + 0x818u)   /* IN [15:0], OUT [31:16] */
#define OTG_DAINTMSK    REG32(OTG_BASE + 0x81Cu)
#define OTG_DIEPCTL(n)  REG32(OTG_BASE + 0x900u + 0x20u * (uint32_t)(n))
#define OTG_DIEPINT(n)  REG32(OTG_BASE + 0x908u + 0x20u * (uint32_t)(n))
#define OTG_DIEPTSIZ(n) REG32(OTG_BASE + 0x910u + 0x20u * (uint32_t)(n))
#define OTG_DOEPCTL(n)  REG32(OTG_BASE + 0xB00u + 0x20u * (uint32_t)(n))
#define OTG_DOEPINT(n)  REG32(OTG_BASE + 0xB08u + 0x20u * (uint32_t)(n))
#define OTG_DOEPTSIZ(n) REG32(OTG_BASE + 0xB10u + 0x20u * (uint32_t)(n))
#define OTG_PCGCCTL     REG32(OTG_BASE + 0xE00u)
#define OTG_FIFO(n)     REG32(OTG_BASE + 0x1000u + 0x1000u * (uint32_t)(n)) /* push to IN n; pop RX at 0 */
#define OTG_GRSTCTL_CSRST   (1u << 0)
#define OTG_GRSTCTL_RXFFLSH (1u << 4)
#define OTG_GRSTCTL_TXFFLSH (1u << 5)
#define OTG_GRSTCTL_AHBIDL  (1u << 31)
#define OTG_GINT_CMOD       (1u << 0)              /* GINTSTS: 1 host mode */
#define OTG_GINT_RXFLVL     (1u << 4)
#define OTG_GINT_USBSUSP    (1u << 11)
#define OTG_GINT_USBRST     (1u << 12)
#define OTG_GINT_ENUMDNE    (1u << 13)
#define OTG_GINT_IEPINT     (1u << 18)
#define OTG_GINT_OEPINT     (1u << 19)
#define OTG_EPCTL_USBAEP    (1u << 15)             /* DIEPCTL and DOEPCTL */
#define OTG_EPCTL_STALL     (1u << 21)
#define OTG_EPCTL_CNAK      (1u << 26)
#define OTG_EPCTL_SNAK      (1u << 27)
#define OTG_EPCTL_SD0PID    (1u << 28)
#define OTG_EPCTL_EPDIS     (1u << 30)
#define OTG_EPCTL_EPENA     (1u << 31)
#define OTG_EPINT_XFRC      (1u << 0)              /* DIEPINT and DOEPINT */
#define OTG_DOEPINT_STUP    (1u << 3)

/* ---- DBGMCU: the chip's ID, and its unique ID ------------------------- */
#define DBGMCU_IDC      REG32(0x5C001000u)          /* DEV_ID [11:0], REV_ID [31:16] */
#define DBGMCU_CR       REG32(0x5C001004u)
/* D1's and D3's debug clocks, and debugging through D1's sleep, stop and
 * standby: without these a debugger can't reach an M7 that's in WFI. */
#define DBGMCU_CR_KEEP_DEBUG 0x00600007u
#define UID_WORD(n)     REG32(0x1FF1E800u + 4u * (uint32_t)(n))   /* 96 bits, n 0 to 2 */

/* ---- Cortex-M core ---------------------------------------------------- */
#define SYST_CSR        REG32(0xE000E010u)          /* SysTick */
#define SYST_RVR        REG32(0xE000E014u)
#define SYST_CVR        REG32(0xE000E018u)
#define SCB_CPACR       REG32(0xE000ED88u)          /* coprocessor access: the FPU */
#define SCB_CCR         REG32(0xE000ED14u)          /* DC [16], IC [17]: the M7's data and instruction caches */
#define SCB_CCR_DC      (1u << 16)
#define SCB_CCR_IC      (1u << 17)
#define SCB_ICIALLU     REG32(0xE000EF50u)          /* write: invalidate the instruction cache */
#define SCB_CCSIDR      REG32(0xE000ED80u)          /* the cache CSSELR picks: sets [27:13] - 1, ways [12:3] - 1 */
#define SCB_CSSELR      REG32(0xE000ED84u)          /* 0: the level 1 data cache */
#define SCB_DCISW       REG32(0xE000EF60u)          /* write: invalidate a data cache line by set [n:5] and way [31:30] */
#define SCB_AIRCR       REG32(0xE000ED0Cu)          /* 0x05FA0004: reset the chip */
#define DEMCR           REG32(0xE000EDFCu)
#define DEMCR_TRCENA    (1u << 24)                  /* turns on the DWT */
#define DWT_CTRL        REG32(0xE0001000u)
#define DWT_CTRL_CYCCNTENA (1u << 0)
#define DWT_CYCCNT      REG32(0xE0001004u)          /* counts CPU cycles */
#define DWT_LAR         REG32(0xE0001FB0u)          /* the M7's DWT is locked until 0xC5ACCE55 is written here */
#define NVIC_ISER(n)    REG32(0xE000E100u + 4u * (uint32_t)(n)) /* enable IRQ 32n + bit */
#define USART3_IRQ      39u
#define OTG_FS_IRQ      101u

/* The clock at reset: the 64 MHz internal oscillator (HSI), undivided, for
 * the M7 and its buses. clock.c raises it to 400 MHz. */
#define H745_HSI_HZ     64000000u

#endif /* H745_H */
