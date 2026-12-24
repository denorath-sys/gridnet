/* SPDX-License-Identifier: GPL-3.0-only */
/* The keyboard controller's part that knows nothing about its chip: contacts that bounce, up to all
 * 64 at once. What it reports goes to the driver of the GD32VF103. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../keyboard-controller/scan.c"
#include "keyboard.h"

static uint32_t state = 1;

static uint32_t rnd(uint32_t n)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % n;
}

int main(int argc, char **argv)
{
	static struct gn_scan s;
	static struct gn_keyboard k;
	bool finger[64] = {false}, told[64] = {false};
	unsigned since[64], reports = 0;
	int first = -1;

	if (argc > 1) {
		state = (uint32_t)atoi(argv[1]);
	}
	gn_scan_init(&s);
	gn_keyboard_init(&k);
	for (int i = 0; i < 64; i++) {
		since[i] = 1000;
	}
	for (int64_t ms = 1; ms < 3000000; ms++) {
		const unsigned wildness = (unsigned)(ms / 100000 % 3); /* somebody types; a hand on the keys; rest */
		uint8_t closed[8] = {0};
		bool down = false;

		for (unsigned i = 0; i < 64; i++) {
			if (since[i] >= 12 && !rnd(wildness == 0 ? 6000 : wildness == 1 ? 60 : finger[i] ? 50 : 200000)) {
				finger[i] = !finger[i];
				since[i] = 0;
			}
			/* In the first 4 ms a contact is anything. */
			if (since[i] < 4 ? rnd(2) : finger[i]) {
				closed[i / 8] |= (uint8_t)(1 << i % 8);
			}
			since[i]++;
		}
		gn_scan_tick(&s, closed);
		for (int i = 0; i < 11; i++) { /* bytes in a ms */
			const int byte = gn_scan_next(&s);

			if (byte < 0) {
				assert(first < 0);
				break;
			}
			(void)gn_keyboard_push(&k, (uint8_t)byte, ms);
			if (first < 0) {
				first = byte;
				assert(first & 0x80);
			} else {
				assert((first ^ byte) == 0xFF);
				assert(first & 0x40 || told[first & 63]); /* nothing is let go twice */
				told[first & 63] = first & 0x40;
				first = -1;
				reports++;
			}
		}
		(void)gn_keyboard_run(&k, ms);
		for (unsigned i = 0; i < 64; i++) {
			down |= finger[i] || since[i] < 10;
			if (wildness != 1 && ms % 100000 > 1000 && since[i] >= 12) {
				assert(told[i] == finger[i]);
				assert((k.down[i / 32] >> i % 32 & 1) == finger[i]);
			}
		}
		if (gn_scan_is_idle(&s)) {
			for (unsigned i = 0; i < 64; i++) {
				assert(!told[i]);
			}
		} else if (ms % 100000 > 1000 && wildness != 1) {
			assert(down || first >= 0);
		}
	}
	printf("stress_scan: ok, %u reports\n", reports);
	return 0;
}
