/* SPDX-License-Identifier: GPL-3.0-only */
/* The size is also in ../terminal/build.sh and ../terminal/terminal.overlay. A multiple of
 * 4 KB, as that is what the chip can protect. */
MEMORY {
	flash (rx) : ORIGIN = 0x08000000, LENGTH = 20K
	ram (rwx) : ORIGIN = 0x20000000, LENGTH = 32K
}
ENTRY(_start)
SECTIONS {
	.text : {
		KEEP(*(.start))
		*(.text .text.* .rodata .rodata.* .srodata .srodata.*)
	} > flash
	/* There is nothing that would copy it. */
	.data : { *(.data .data.* .sdata .sdata.*) } > flash
	ASSERT(SIZEOF(.data) == 0, "the bootloader must not have variables that start with a value")
	.bss (NOLOAD) : ALIGN(4) {
		bss_start = .;
		__global_pointer$ = . + 0x800;
		*(.sbss .sbss.* .bss .bss.* COMMON)
		. = ALIGN(4);
		bss_end = .;
	} > ram
	.boot_stack (NOLOAD) : ALIGN(16) {
		boot_stack = .;
		. = ORIGIN(ram) + LENGTH(ram);
		boot_stack_end = .;
	} > ram
}
