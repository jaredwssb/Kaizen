/* Synthetic test layout inside core 0's direct DRAM mapping. No flash target. */
ENTRY(_start)
MEMORY {
    IMAGE (rx) : ORIGIN = 0x00100000, LENGTH = 64K
    RAM   (rw) : ORIGIN = 0x00110000, LENGTH = 1M
}
SECTIONS {
    .text : { KEEP(*(.text.start)) *(.text*) *(.rodata*) } > IMAGE
    .data : {
        __data_start = .;
        *(.data*)
        . = ALIGN(4);
        __data_end = .;
    } > RAM AT> IMAGE
    __data_load = LOADADDR(.data);
    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss*) *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > RAM
    __stack_top = ORIGIN(RAM) + LENGTH(RAM);
    __stack_bottom = __stack_top - 16K;
    ASSERT(__bss_end <= __stack_bottom, "experiment overlaps stack")
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
}
