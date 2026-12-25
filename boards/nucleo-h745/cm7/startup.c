/* ============================================================
 *  startup.c — the M7's vector table and reset handler.
 *
 *  Reset: turn on the FPU (the code is built for it), copy .data from
 *  flash to DTCM, clear .bss, .axibss and .dtcmbss (h745_cm7.ld), run constructors, then main. The table
 *  runs as far as the last interrupt that's used; the entries between
 *  are 0, for interrupts that are never enabled.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "h745.h"
#include "board.h"
#include "usb_cdc.h"

#include <stdint.h>
#include <string.h>

extern uint32_t _estack, _sidata, _sdata, _edata, _sbss, _ebss, _saxibss, _eaxibss, _sdtcmbss, _edtcmbss;
extern int main(void);
extern void __libc_init_array(void);

void Reset_Handler(void);
void SysTick_Handler(void);
static void fault_handler(void);

/* __libc_init_array calls these around the constructors. */
void _init(void) {}
void _fini(void) {}

void Reset_Handler(void) {
    SCB_CPACR |= 0xFu << 20;               /* CP10 and CP11: the FPU */
    __asm__ volatile("dsb\n isb" ::: "memory");
    memcpy(&_sdata, &_sidata, (size_t)((char *)&_edata - (char *)&_sdata));
    memset(&_sbss, 0, (size_t)((char *)&_ebss - (char *)&_sbss));
    memset(&_saxibss, 0, (size_t)((char *)&_eaxibss - (char *)&_saxibss));
    memset(&_sdtcmbss, 0, (size_t)((char *)&_edtcmbss - (char *)&_sdtcmbss));
    __libc_init_array();
    main();
    for (;;) __asm__ volatile("wfi");
}

/* A fault: blink the red LED (LD3) fast, for ever. */
static void fault_handler(void) {
    __asm__ volatile("cpsid i");
    board_fault_blink();
}

typedef void (*Vector)(void);

__attribute__((section(".isr_vector"), used))
static const Vector g_vectors[16 + OTG_FS_IRQ + 1] = {
    (Vector)(uintptr_t)&_estack,           /* initial stack pointer */
    Reset_Handler,
    fault_handler,                         /* NMI */
    fault_handler,                         /* HardFault */
    fault_handler,                         /* MemManage */
    fault_handler,                         /* BusFault */
    fault_handler,                         /* UsageFault */
    0, 0, 0, 0,
    fault_handler,                         /* SVCall */
    fault_handler,                         /* DebugMonitor */
    0,
    fault_handler,                         /* PendSV */
    SysTick_Handler,
    [16 + USART3_IRQ] = USART3_IRQHandler,
    [16 + OTG_FS_IRQ] = OTG_FS_IRQHandler,
};
