/* h745_cm7.ld -- the Cortex-M7's program on the STM32H745.
 *
 * Code and constants in flash bank 1 (where the M7 boots: bank 2 is the
 * M4's). Data, bss and the stack in DTCM, the M7's own zero-wait RAM;
 * the heap in AXI SRAM. ITCM (64 KB at 0) is for the VM's hot code later.
 * DMA can't reach DTCM: buffers for USB, Ethernet or SAI go in SRAM.
 * Public domain (CC0). No warranty. */

ENTRY(Reset_Handler)

MEMORY
{
    ITCM    (rwx) : ORIGIN = 0x00000000, LENGTH = 64K
    FLASH   (rx)  : ORIGIN = 0x08000000, LENGTH = 1024K
    DTCM    (rw)  : ORIGIN = 0x20000000, LENGTH = 128K
    AXISRAM (rw)  : ORIGIN = 0x24000000, LENGTH = 512K
}

_estack     = ORIGIN(DTCM) + LENGTH(DTCM);
_stack_size = 16K;
_heap_start = ORIGIN(AXISRAM);
_heap_end   = ORIGIN(AXISRAM) + LENGTH(AXISRAM);

SECTIONS
{
    .isr_vector : { KEEP(*(.isr_vector)) } > FLASH

    .text : {
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > FLASH

    .ARM.exidx : { *(.ARM.exidx .ARM.exidx.*) } > FLASH

    .init_array : {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array))
        PROVIDE_HIDDEN(__preinit_array_end = .);
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT(.fini_array.*)))
        KEEP(*(.fini_array))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } > FLASH

    .data : {
        . = ALIGN(4);
        _sdata = .;
        *(.data .data.*)
        . = ALIGN(4);
        _edata = .;
    } > DTCM AT > FLASH
    _sidata = LOADADDR(.data);

    .bss (NOLOAD) : {
        . = ALIGN(4);
        _sbss = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > DTCM

    ASSERT(_ebss + _stack_size <= _estack, "DTCM: data and bss leave too little room for the stack")
}
