/* SPDX-License-Identifier: GPL-3.0-only */
#include "scan.h"

#define QUEUE ((uint8_t)sizeof(((struct gn_scan *)0)->queue))

void gn_scan_init(struct gn_scan *s)
{
	uint8_t *const bytes = (uint8_t *)s;

	/* There is no memset() on the chip; and nobody may make one of this. */
	for (unsigned i = 0; i < sizeof(*s); i++) {
		((volatile uint8_t *)bytes)[i] = 0;
	}
}

void gn_scan_tick(struct gn_scan *s, const uint8_t closed[8])
{
	const bool again = ++s->ms >= GN_SCAN_REPEAT;

	if (again) {
		s->ms = 0;
	}
	for (unsigned row = 0; row < 8; row++) {
		const uint8_t other = closed[row] ^ s->down[row];
		uint8_t *const a = &s->count[0][row], *const b = &s->count[1][row], *const c = &s->count[2][row];

		/* Add 1 where the contact is not as the key, and start at 0 where it is. */
		*c = (uint8_t)((*c ^ (*a & *b)) & other);
		*b = (uint8_t)((*b ^ *a) & other);
		*a = (uint8_t)(~*a & other);

		const uint8_t changed = *a & (uint8_t)~*b & *c; /* 5 */

		s->down[row] ^= changed;
		*a &= (uint8_t)~changed;
		*c &= (uint8_t)~changed;
		for (unsigned column = 0; column < 8; column++) {
			if (changed >> column & 1) {
				const uint8_t next = (uint8_t)((s->head + 1) % QUEUE);

				/* If it is full, the key is reported within GN_SCAN_REPEAT, or missed there. */
				if (next != s->tail) {
					s->queue[s->head] = (uint8_t)(0x80 | ((unsigned)s->down[row] >> column & 1) << 6 | row << 3 | column);
					s->head = next;
				}
			}
		}
		if (again) {
			s->again[row] = s->down[row];
		}
	}
}

int gn_scan_next(struct gn_scan *s)
{
	uint8_t first = s->half;

	if (first) {
		s->half = 0;
		return (uint8_t)~first;
	}
	if (s->head != s->tail) {
		first = s->queue[s->tail];
		s->tail = (uint8_t)((s->tail + 1) % QUEUE);
	}
	for (unsigned key = 0; key < 64 && !first; key++) {
		const uint8_t bit = (uint8_t)(1 << key % 8);

		if (s->again[key / 8] & bit) {
			s->again[key / 8] &= (uint8_t)~bit;
			if (s->down[key / 8] & bit) {
				first = (uint8_t)(0xC0 | key);
			}
		}
	}
	s->half = first;
	return first ? first : -1;
}

bool gn_scan_is_idle(const struct gn_scan *s)
{
	uint8_t any = s->half | (s->head ^ s->tail);

	for (unsigned row = 0; row < 8; row++) {
		any |= s->down[row] | s->count[0][row] | s->count[1][row] | s->count[2][row];
	}
	return !any;
}
