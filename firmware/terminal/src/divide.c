/* SPDX-License-Identifier: GPL-3.0-only */
/* What the compiler calls for dividing 64 bits by 64. libgcc's are three times 900 bytes. All the
 * times are divided by less than 65536, and that is as quick as there; the others are double
 * cells of Forth, for which some 700 clocks will do. */
#include <stdint.h>

uint64_t __udivdi3(uint64_t a, uint64_t b);
int64_t __divdi3(int64_t a, int64_t b);
int64_t __moddi3(int64_t a, int64_t b);

static uint64_t divide(uint64_t a, uint64_t b, uint64_t *rest)
{
	uint64_t r = 0;

	if (b >> 16 == 0) {
		const uint32_t by = (uint32_t)b;
		uint32_t left = 0;

		for (unsigned i = 0; i < 4 && by; i++) {
			left = left << 16 | (uint32_t)(a >> 48);
			a = a << 16 | left / by;
			left %= by;
		}
		*rest = left;
		return a;
	}
	/* The bits of the result move into `a` while its own move out. */
	for (unsigned i = 0; i < 64; i++) {
		const uint64_t carry = r >> 63;

		r = r << 1 | a >> 63;
		a <<= 1;
		if (carry || r >= b) {
			r -= b;
			a |= 1;
		}
	}
	*rest = r;
	return a;
}

static uint64_t size_of(int64_t v)
{
	return v < 0 ? -(uint64_t)v : (uint64_t)v;
}

uint64_t __udivdi3(uint64_t a, uint64_t b)
{
	uint64_t rest;

	return divide(a, b, &rest);
}

int64_t __divdi3(int64_t a, int64_t b)
{
	uint64_t rest;
	const uint64_t result = divide(size_of(a), size_of(b), &rest);

	return (int64_t)((a ^ b) < 0 ? -result : result);
}

int64_t __moddi3(int64_t a, int64_t b)
{
	uint64_t rest;

	divide(size_of(a), size_of(b), &rest);
	return (int64_t)(a < 0 ? -rest : rest);
}
