/* ============================================================
 *  board.c — see board.h. Also the platform layer's clock and sleep
 *  (vm/host_platform.h): SysTick counts milliseconds. These replace
 *  platform_stub.c's weak versions when the library is linked.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "board.h"
#include "clock.h"
#include "h745.h"
#include "rtt.h"
#include "usb_cdc.h"
#include "vm/host_platform.h"

#include <stdint.h>

void SysTick_Handler(void);

/* Typed bytes: the interrupt writes rx_head, the program reads rx_tail. */
static uint8_t           g_rx[256];
static volatile uint32_t g_rx_head, g_rx_tail;

static volatile uint32_t g_ms;
static ClockInfo         g_clock;

static const struct { int port, pin; } k_leds[] = {
    [LED_GREEN]  = { PORT_B, 0 },
    [LED_YELLOW] = { PORT_E, 1 },
    [LED_RED]    = { PORT_B, 14 },
};

static void gpio_mode(int port, int pin, uint32_t mode) {
    uint32_t m = GPIO_MODER(port);
    m &= ~(3u << (pin * 2));
    m |= mode << (pin * 2);
    GPIO_MODER(port) = m;
}

void board_pin_af(int port, int pin, uint32_t af) {
    volatile uint32_t *afr = pin < 8 ? &GPIO_AFRL(port) : &GPIO_AFRH(port);
    int shift = (pin & 7) * 4;
    *afr = (*afr & ~(0xFu << shift)) | (af << shift);
    GPIO_OSPEEDR(port) |= 2u << (pin * 2);  /* high speed */
    gpio_mode(port, pin, GPIO_MODE_AF);
}

static void leds_init(void) {
    for (int i = 0; i < 3; i++) {
        board_led(i, 0);
        gpio_mode(k_leds[i].port, k_leds[i].pin, GPIO_MODE_OUTPUT);
    }
}

void board_led(int led, int on) {
    uint32_t bit = 1u << k_leds[led].pin;
    GPIO_BSRR(k_leds[led].port) = on ? bit : bit << 16;
}

void board_led_toggle(int led) {
    board_led(led, !(GPIO_ODR(k_leds[led].port) & (1u << k_leds[led].pin)));
}

static void uart_init(void) {
    RCC_APB1LENR |= RCC_APB1LENR_USART3EN;
    (void)RCC_APB1LENR;                    /* let the enable land */
    board_pin_af(PORT_D, 8, 7);            /* AF7: USART3 TX */
    board_pin_af(PORT_D, 9, 7);            /*      USART3 RX */
    /* Its kernel clock is APB1's. */
    USART3_BRR = (g_clock.apb_hz + 115200u / 2) / 115200u;
    USART3_CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_RXNEIE | USART_CR1_UE;
    NVIC_ISER(USART3_IRQ / 32u) = 1u << (USART3_IRQ % 32u);
}

static void uart_putc(char c) {
    while (!(USART3_ISR & USART_ISR_TXE)) {}
    USART3_TDR = (uint8_t)c;
}

/* The USB port and the UART get \r\n for each \n, as terminals want;
 * RTT gets the bytes as they are. */
void USART3_IRQHandler(void) {
    uint32_t isr = USART3_ISR;
    if (isr & USART_ISR_ORE) USART3_ICR = USART_ISR_ORE;   /* bytes lost; carry on */
    if (isr & USART_ISR_RXNE) {
        uint8_t  c = (uint8_t)USART3_RDR;  /* reading it clears RXNE */
        uint32_t next = (g_rx_head + 1u) % sizeof g_rx;
        if (next != g_rx_tail) {           /* full: drop it */
            g_rx[g_rx_head] = c;
            g_rx_head = next;
        }
    }
}

int board_console_getc(void) {
    uint32_t tail = g_rx_tail;
    if (tail == g_rx_head) return -1;
    int c = g_rx[tail];
    g_rx_tail = (tail + 1u) % sizeof g_rx;
    return c;
}

void board_console_write(const char *data, size_t len) {
    size_t start = 0;
    for (size_t i = 0; i < len; i++) {
        if (data[i] != '\n') continue;
        usb_cdc_write(data + start, i - start);
        usb_cdc_write("\r\n", 2);
        start = i + 1;
    }
    usb_cdc_write(data + start, len - start);
    rtt_write(data, len);
    for (size_t i = 0; i < len; i++) {
        if (data[i] == '\n') uart_putc('\r');
        uart_putc(data[i]);
    }
}

void board_init(void) {
    DBGMCU_CR |= DBGMCU_CR_KEEP_DEBUG;     /* the main loop sleeps in WFI */
    g_clock = clock_init();
    RCC_AHB4ENR |= (1u << PORT_B) | (1u << PORT_D) | (1u << PORT_E);
    (void)RCC_AHB4ENR;
    leds_init();
    rtt_init();
    uart_init();
    SYST_RVR = g_clock.sys_hz / 1000u - 1u; /* 1 ms */
    SYST_CVR = 0;
    SYST_CSR = 7;                          /* the core's clock, interrupt, on */
}

const ClockInfo *board_clock(void) {
    return &g_clock;
}

void board_fault_blink(void) {
    RCC_AHB4ENR |= 1u << PORT_B;
    (void)RCC_AHB4ENR;
    gpio_mode(PORT_B, 14, GPIO_MODE_OUTPUT);
    for (;;) {
        GPIO_ODR(PORT_B) ^= 1u << 14;
        for (volatile uint32_t i = 0; i < 800000u; i++) {}
    }
}

void SysTick_Handler(void) {
    g_ms++;
}

/* ---- The platform layer (vm/host_platform.h) ------------------------- */

uint32_t host_platform_monotonic_ms(void *userdata) {
    (void)userdata;
    return g_ms;
}

void host_platform_sleep_ms(unsigned ms) {
    uint32_t start = g_ms;
    while (g_ms - start < ms) __asm__ volatile("wfi");
}
