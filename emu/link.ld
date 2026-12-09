ENTRY(_start)
SECTIONS {
    . = 0x00010000;
    .text : { *(.text.start) *(.text*) *(.icode*) *(.rodata*) *(.irodata*) }
    .data : { *(.data*) *(.idata*) }
    .bss : { *(.bss*) *(.ibss*) *(COMMON) }
}
