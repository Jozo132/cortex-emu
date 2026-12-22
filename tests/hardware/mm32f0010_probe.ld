ENTRY(Reset_Handler)

MEMORY {
    SRAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x0700
}

SECTIONS {
    .isr_vector : {
        KEEP(*(.isr_vector))
    } > SRAM

    .text : {
        *(.text*)
        *(.rodata*)
    } > SRAM

    .data : {
        *(.data*)
    } > SRAM

    .bss (NOLOAD) : {
        *(.bss*)
        *(COMMON)
    } > SRAM

    /DISCARD/ : {
        *(.ARM.*)
        *(.comment)
        *(.note*)
    }
}
