/* QEMU's "virt" machine: RAM from 0x80000000. */
ENTRY(_start)
SECTIONS
{
	. = 0x80000000;
	.text : { *(.text.start) *(.text .text.*) }
	.rodata : { *(.rodata .rodata.* .srodata .srodata.*) }
	.data : { *(.data .data.*) }
	. = ALIGN(16);
	__global_pointer$ = . + 0x800;
	.sdata : { *(.sdata .sdata.*) }
	bss_start = .;
	.bss : { *(.sbss .sbss.* .bss .bss.* COMMON) }
	. = ALIGN(16);
	bss_end = .;
	. += 0x10000;
	stack_top = .;
	heap_start = .;
}
