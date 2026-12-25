ENTRY(Reset_Handler)
MEMORY {
    SRAM (rwx) : ORIGIN = 0x20000000, LENGTH = 256K
}
SECTIONS {
    .vectors 0x20000000 : {
        KEEP(*(.vectors))
    } > SRAM
    .text : {
        *(.text*)
        *(.rodata*)
    } > SRAM
    .data : {
        *(.data*)
    } > SRAM
    .bss : {
        *(.bss*)
        *(COMMON)
    } > SRAM
}
