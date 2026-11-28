ENTRY(Reset_Handler)
MEMORY { SRAM (rwx) : ORIGIN = 0x20000000, LENGTH = 320K }
_estack = ORIGIN(SRAM) + LENGTH(SRAM);
SECTIONS {
 .isr_vector : { KEEP(*(.isr_vector)) } > SRAM
 .text : { *(.text*) *(.rodata*) KEEP(*(.init)) KEEP(*(.fini)) . = ALIGN(4); } > SRAM
 .ARM.exidx : { *(.ARM.exidx*) } > SRAM
 .data : { . = ALIGN(4); _sdata = .; *(.data*) . = ALIGN(4); _edata = .; } > SRAM
 _sidata = LOADADDR(.data);
 .bss (NOLOAD) : { . = ALIGN(8); _sbss = .; *(.bss*) *(COMMON) . = ALIGN(8); _ebss = .; } > SRAM
 PROVIDE(end = _ebss);
 ASSERT(_ebss + 4096 < _estack, "SRAM image leaves insufficient interrupt stack")
}
