/* SPDX-License-Identifier: GPL-3.0-only */
	.section .start, "ax"
	.globl _start
_start:
	csrci mstatus, 8
	/* The chip shows its flash at 0 when it starts; go to where it is linked. */
	lui t0, %hi(1f)
	jr %lo(1f)(t0)
1:
	.option push
	.option norelax
	la gp, __global_pointer$
	.option pop
	la sp, boot_stack_end
	la a0, bss_start
	la a1, bss_end
2:
	sw zero, 0(a0)
	addi a0, a0, 4
	bltu a0, a1, 2b
	call boot
	jr a0
