/* SPDX-License-Identifier: GPL-3.0-only */
#include "keyboard.h"

#include <string.h>

/* The controller reports every key that is down once in 100 ms. */
#define FORGET_AFTER 350
#define REPEAT_AFTER 400
#define REPEAT_EVERY 50

/* In the tables: ISO 8859-9, and below 0x20 these. */
enum { NONE, SHIFT, FN, UP, DOWN, LEFT, RIGHT, BACKSPACE = 8, TAB, LIGHT, DARKER, BRIGHTER, ENTER, KEYBOARD, ESCAPE = 0x1B };

#define SHIFT_KEY 24
#define FN_KEY 37

/* Row by row from the left; then the block on the right, and the arrows. */
static const uint8_t plain[GN_KEYBOARD_KEYS] = {
	'q', 'w', 'e', 'r', 't', 'y', 'u', 0xFD, 'o', 'p', 0xF0, 0xFC, /* ı ğ ü */
	'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', 0xFE, 'i', ENTER, /* ş */
	SHIFT, 'z', 'x', 'c', 'v', 'b', 'n', 'm', 0xF6, 0xE7, '.', BACKSPACE, /* ö ç */
	ESCAPE, FN, ' ', TAB,
	LIGHT, DARKER, BRIGHTER, KEYBOARD,
	'7', '8', '9', '/',
	'4', '5', '6', '*',
	'1', '2', '3', '-',
	'0', '.', ENTER, '+',
	UP, DOWN, LEFT, RIGHT,
};

/* With Fn; where there is nothing, as without. */
static const uint8_t with_fn[GN_KEYBOARD_KEYS] = {
	'1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '*', '-',
	'@', '!', '?', '/', '\\', '(', ')', '+', '=', ':', ';', 0,
	0, '<', '>', '"', '\'', '[', ']', '#', '%', '&', ',', 0,
	0, 0, 0, 0,
	0, 0, 0, 0,
	0, UP, 0, 0,
	LEFT, 0, RIGHT, 0,
	0, DOWN, 0, 0,
};

/* With both. */
static const uint8_t with_both[][2] = {
	{3, '$'}, {15, '|'}, {16, '`'}, {25, '^'}, {26, '~'}, {29, '{'}, {30, '}'}, {34, '_'},
};

static bool is_down(const struct gn_keyboard *k, unsigned key)
{
	return k->down[key / 32] >> key % 32 & 1;
}

static uint32_t meaning(const struct gn_keyboard *k, unsigned key)
{
	static const uint16_t special[] = {
		[UP] = GN_KEY_UP, [DOWN] = GN_KEY_DOWN, [LEFT] = GN_KEY_LEFT, [RIGHT] = GN_KEY_RIGHT, [LIGHT] = GN_KEY_LIGHT,
		[DARKER] = GN_KEY_DARKER, [BRIGHTER] = GN_KEY_BRIGHTER, [KEYBOARD] = GN_KEY_KEYBOARD,
		[BACKSPACE] = GN_KEY_BACKSPACE, [TAB] = GN_KEY_TAB, [ENTER] = GN_KEY_ENTER,
	};
	const bool shift = is_down(k, SHIFT_KEY);
	uint8_t c = plain[key];

	if (is_down(k, FN_KEY)) {
		c = with_fn[key] ? with_fn[key] : c;
		for (size_t i = 0; shift && i < sizeof(with_both) / sizeof(with_both[0]); i++) {
			if (with_both[i][0] == key) {
				c = with_both[i][1];
			}
		}
	} else if (shift) {
		if (key == 34) {
			c = ',';
		} else if ((c >= 'a' && c <= 'z') || c >= 0xE0) {
			c = c == 'i' ? 0xDD : c == 0xFD ? 'I' : (uint8_t)(c - 0x20);
		}
	}
	if (c < sizeof(special) / sizeof(special[0])) {
		return special[c];
	}
	/* The six letters that are elsewhere in Unicode. */
	switch (c) {
	case 0xD0:
		return 0x11E;
	case 0xDD:
		return 0x130;
	case 0xDE:
		return 0x15E;
	case 0xF0:
		return 0x11F;
	case 0xFD:
		return 0x131;
	case 0xFE:
		return 0x15F;
	default:
		return c;
	}
}

/* Not the letters, as in the screens they are commands, nor Enter. */
static bool can_repeat(uint32_t c)
{
	return c == GN_KEY_BACKSPACE || (c >= GN_KEY_UP && c <= GN_KEY_RIGHT) || c == GN_KEY_DARKER || c == GN_KEY_BRIGHTER;
}

void gn_keyboard_init(struct gn_keyboard *k)
{
	memset(k, 0, sizeof(*k));
}

uint32_t gn_keyboard_push(struct gn_keyboard *k, uint8_t byte, int64_t now)
{
	const uint8_t first = k->first;
	const unsigned key = first & 0x3F;
	const uint32_t bit = (uint32_t)1 << key % 32;

	k->first = byte & 0x80 ? byte : 0;
	if (!first || (first ^ byte) != 0xFF) {
		return 0;
	}
	if (!(first & 0x40)) {
		k->down[key / 32] &= ~bit;
		k->fresh[key / 32] &= ~bit;
		if (key == k->last) {
			k->repeats = 0;
		}
		return 0;
	}
	k->fresh[key / 32] |= bit;
	if (is_down(k, key)) {
		return 0;
	}
	k->down[key / 32] |= bit;

	const uint32_t c = meaning(k, key);

	if (c) {
		k->last = (uint8_t)key;
		k->repeats = can_repeat(c) ? c : 0;
		k->repeat_at = now + REPEAT_AFTER;
	}
	return c;
}

uint32_t gn_keyboard_run(struct gn_keyboard *k, int64_t now)
{
	/* What is not reported any more has been let go, and the report of that was lost. */
	if (now - k->seen >= FORGET_AFTER) {
		k->seen = now;
		for (int i = 0; i < 2; i++) {
			k->down[i] &= k->fresh[i];
			k->fresh[i] = 0;
		}
		if (!is_down(k, k->last)) {
			k->repeats = 0;
		}
	}
	if (!k->repeats || now < k->repeat_at) {
		return 0;
	}
	k->repeat_at = now + REPEAT_EVERY; /* those missed are not made up for */
	return k->repeats;
}
