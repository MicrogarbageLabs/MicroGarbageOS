/* h745_cm7.ld -- the Cortex-M7's program on the STM32H745.
 *
 * Code and constants in flash bank 1 (where the M7 boots: bank 2 is the
 * M4's). Data, bss and the stack in DTCM, the M7's own zero-wait RAM;
 * in AXI SRAM, the library's bss and the VMs' memory (.axibss), then
 * the heap. In D2's SRAM, the VMs' RAM disks (.d2bss: not zeroed, and
 * its clocks are off until vmhost.c turns them on). ITCM (64 KB at 0) is
 * the translator's code (vmhost.c gives it to vm_jit_set_code_buffer):
 * nothing is linked there.
 * DMA can't reach DTCM: buffers for USB, Ethernet or SAI go in SRAM.
 * Public domain (CC0). No warranty. */

ENTRY(Reset_Handler)

MEMORY
{
    ITCM    (rwx) : ORIGIN = 0x00000000, LENGTH = 64K
    FLASH   (rx)  : ORIGIN = 0x08000000, LENGTH = 1024K
    DTCM    (rw)  : ORIGIN = 0x20000000, LENGTH = 128K
    AXISRAM (rw)  : ORIGIN = 0x24000000, LENGTH = 512K
    D2SRAM  (rw)  : ORIGIN = 0x30000000, LENGTH = 288K   /* SRAM1, 2 and 3, end to end */
}

_estack     = ORIGIN(DTCM) + LENGTH(DTCM);
_stack_size = 16K;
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

    /* The library's bss that the VMs touch at every instruction: the
     * interpreter's block cache (vm_core.c), in DTCM, which isn't
     * cached, so it doesn't push the guests' memory out of the 16 KB
     * data cache. Zeroed at reset. Before .axibss, for the same reason. */
    .dtcmbss (NOLOAD) : {
        . = ALIGN(4);
        _sdtcmbss = .;
        *libmicrogarbage-cm7.a:vm_core.c.o(.bss.g_vmblk_*)
        . = ALIGN(4);
        _edtcmbss = .;
    } > DTCM

    /* Zeroed at reset like .bss, but in AXI SRAM: the library's bss (the
     * TUI's canvases, the tile arena) and what the board puts in
     * .axibss (the VMs' slabs). Then the heap, to the end. Before .bss:
     * the first rule an input section matches is the one it takes. */
    .axibss (NOLOAD) : {
        . = ALIGN(8);
        _saxibss = .;
        *libmicrogarbage-cm7.a:*(.bss .bss.* COMMON)
        *(.axibss .axibss.*)
        . = ALIGN(8);
        _eaxibss = .;
    } > AXISRAM
    _heap_start = _eaxibss;

    .d2bss (NOLOAD) : {
        . = ALIGN(8);
        *(.d2bss .d2bss.*)
    } > D2SRAM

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
