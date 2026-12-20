ENTRY(entry)
SECTIONS {
  .text 0x20000800 : { *(.entry) *(.text*) *(.rodata*) . = ALIGN(4); }
}
