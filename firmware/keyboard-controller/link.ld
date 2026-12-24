/* CH32V203K8T6. The flash is at 0x08000000 and, for the processor, also at 0. */
ENTRY(_start)
MEMORY
{
	flash (rx) : ORIGIN = 0, LENGTH = 64K
	ram (rw) : ORIGIN = 0x20000000, LENGTH = 20K
}
SECTIONS
{
	.text : { *(.text.start) *(.text .text.*) *(.rodata .rodata.* .srodata .srodata.*) } > flash
	/* Nobody copies initial values to RAM; there must be none. */
	.data : { *(.data .data.* .sdata .sdata.*) } > ram
	ASSERT(SIZEOF(.data) == 0, "initialised variables")
	__global_pointer$ = ORIGIN(ram) + 0x800;
	.bss (NOLOAD) : { . = ALIGN(4); bss_start = .; *(.sbss .sbss.* .bss .bss.* COMMON) . = ALIGN(4); bss_end = .; } > ram
	stack_top = ORIGIN(ram) + LENGTH(ram);
}
