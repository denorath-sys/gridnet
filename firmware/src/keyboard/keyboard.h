/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The Terminal's keyboard, as its controller reports it over a UART (docs/keyboard.md).
 * What stands on which key is decided here. Plain C99, no RTOS, no allocation.
 *
 *     for each byte:          key = gn_keyboard_push(&k, byte, now);
 *     every 50 ms or sooner:  key = gn_keyboard_run(&k, now);
 *     if (key == GN_KEY_KEYBOARD) { the light of the keys, on or off }
 *     else if (key) { gn_ui_key(&ui, key); }
 */
#ifndef GRIDNET_KEYBOARD_H
#define GRIDNET_KEYBOARD_H

#include "../ui/ui.h"

#define GN_KEYBOARD_BAUD 115200
#define GN_KEYBOARD_KEYS 64 /* 60, and the four directions of the stick */

/* All private to keyboard.c. */
struct gn_keyboard {
	int64_t seen, repeat_at;
	uint32_t repeats;            /* a key as gn_ui_key() has it, or 0 */
	uint32_t down[2], fresh[2];  /* a bit for each key; and those reported since `seen` */
	uint8_t first, last;         /* half of a report, or 0; the key that repeats */
};

void gn_keyboard_init(struct gn_keyboard *k);
/* Both return a character or an enum gn_key for gn_ui_key(), or 0. `now` in ms. */
uint32_t gn_keyboard_push(struct gn_keyboard *k, uint8_t byte, int64_t now);
uint32_t gn_keyboard_run(struct gn_keyboard *k, int64_t now);

#endif
