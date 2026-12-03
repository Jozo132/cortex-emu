ENTRY(probe_start)
MEMORY { RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x1000 }
SECTIONS {
    .vectors : { KEEP(*(.vectors)) } > RAM
    .text : { *(.text*) *(.rodata*) } > RAM
    .data : { *(.data*) } > RAM
    .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM
    /DISCARD/ : { *(.comment*) *(.ARM.exidx*) *(.ARM.extab*) }
}
ASSERT(. <= 0x20001000, "Probe overlaps report memory")