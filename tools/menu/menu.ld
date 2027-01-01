SECTIONS {
  . = 0;
  .text : { *(.head) *(.text*) }
  .rodata : { *(.rodata*) }
  .data : { *(.data*) }
  .got : { *(.got*) }
  .bss : { *(.bss*) *(COMMON) }
  ASSERT(. <= 0x1f0000, "the menu is too big")
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
