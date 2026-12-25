ENTRY(reset_handler)
MEMORY { RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x3000 }
SECTIONS {
    .vectors : { KEEP(*(.vectors)) } > RAM
    .text : { *(.text*) *(.rodata*) } > RAM
    .data : { *(.data*) } > RAM
    .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM
    /DISCARD/ : { *(.comment*) *(.ARM.exidx*) *(.ARM.extab*) }
}
ASSERT(. <= 0x20003000, "Probe overlaps report memory")
