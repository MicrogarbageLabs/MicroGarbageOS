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
#define RCC_AHB4ENR     REG32(RCC_BASE + 0x0E0u)   /* bit n: GPIO port n (A = 0) */
#define RCC_APB1LENR    REG32(RCC_BASE + 0x0E8u)
#define RCC_APB1LENR_USART3EN (1u << 18)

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
#define USART3_TDR      REG32(USART3_BASE + 0x28u)
#define USART_CR1_UE    (1u << 0)
#define USART_CR1_RE    (1u << 2)
#define USART_CR1_TE    (1u << 3)
#define USART_ISR_TXE   (1u << 7)

/* ---- DBGMCU: the chip's ID --------------------------------------------- */
#define DBGMCU_IDC      REG32(0x5C001000u)          /* DEV_ID [11:0], REV_ID [31:16] */

/* ---- Cortex-M core ---------------------------------------------------- */
#define SYST_CSR        REG32(0xE000E010u)          /* SysTick */
#define SYST_RVR        REG32(0xE000E014u)
#define SYST_CVR        REG32(0xE000E018u)
#define SCB_CPACR       REG32(0xE000ED88u)          /* coprocessor access: the FPU */

/* The clock at reset: the 64 MHz internal oscillator (HSI), undivided, for
 * the M7 and its buses. The board code doesn't change it yet: that needs
 * the power supply configured first (SMPS on this board), then the PLL. */
#define H745_HSI_HZ     64000000u

#endif /* H745_H */
