ENTRY(Reset_Handler)
MEMORY {
 VECT (rx) : ORIGIN = APP_VECT, LENGTH = 16K
 CODE (rx) : ORIGIN = APP_CODE, LENGTH = APP_CODE_SIZE
 RAM (rwx) : ORIGIN = APP_DATA, LENGTH = APP_DATA_SIZE
}
_estack = ORIGIN(RAM) + LENGTH(RAM);
SECTIONS {
 .isr_vector : { KEEP(*(.isr_vector)) } > VECT
 .text : { *(.text*) *(.rodata*) KEEP(*(.init)) KEEP(*(.fini)) . = ALIGN(4); } > CODE
 .ARM.exidx : { *(.ARM.exidx*) } > CODE
 .data : { . = ALIGN(4); _sdata = .; *(.data*) . = ALIGN(4); _edata = .; } > RAM AT>CODE
 _sidata = LOADADDR(.data);
 .bss (NOLOAD) : { . = ALIGN(8); _sbss = .; *(.bss*) *(COMMON) . = ALIGN(8); _ebss = .; } > RAM
 PROVIDE(end = _ebss);
 ASSERT(_ebss + 4096 < _estack, "RAM overflow")
}
