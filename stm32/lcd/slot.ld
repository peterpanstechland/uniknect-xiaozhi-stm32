ENTRY(Reset_Handler)
MEMORY {
 SRAM (rwx) : ORIGIN = 0x20000000, LENGTH = 320K
 LCD (rx) : ORIGIN = 0x08100000, LENGTH = 512K
}
_estack = ORIGIN(SRAM) + LENGTH(SRAM);
SECTIONS {
 .isr_vector : { KEEP(*(.isr_vector)) } > SRAM
 .lcd : {
   *libofficial_lcd.a:*(.text* .rodata*)
   *(.text.lcd_english_classifier .text.arm_q7* .text.arm_relu* .text.arm_nn* .text.arm_depthwise*)
   *(.rodata*)
   . = ALIGN(4);
 } > LCD
 .text : { *(.text*) KEEP(*(.init)) KEEP(*(.fini)) . = ALIGN(4); } > SRAM
 .ARM.exidx : { *(.ARM.exidx*) } > SRAM
 .data : { . = ALIGN(4); _sdata = .; *(.data*) . = ALIGN(4); _edata = .; } > SRAM
 _sidata = LOADADDR(.data);
 .bss (NOLOAD) : { . = ALIGN(8); _sbss = .; *(.bss*) *(COMMON) . = ALIGN(8); _ebss = .; } > SRAM
 PROVIDE(end = _ebss);
 ASSERT(_ebss + 4096 < _estack, "Insufficient RAM for interrupt stack")
}
