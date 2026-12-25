ENTRY(_start)
MEMORY {
    SRAM (rwx) : ORIGIN = 0x20000000, LENGTH = 256K
}
SECTIONS {
    .text 0x20000000 : {
        KEEP(*(.text.start))
        *(.text*)
        *(.rodata*)
        *(.srodata*)
    } > SRAM
    .data : {
        *(.data*)
        *(.sdata*)
    } > SRAM
    .bss : {
        *(.bss*)
        *(.sbss*)
        *(COMMON)
    } > SRAM
}
