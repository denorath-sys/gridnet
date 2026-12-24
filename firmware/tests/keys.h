/* SPDX-License-Identifier: GPL-3.0-only */
/* Which keys somebody presses for a character, as places on the keyboard (docs/keyboard.md). */
#ifndef KEYS_H
#define KEYS_H
#include <assert.h>
#include <string.h>

#include "ui.h"

#define KEY_SHIFT 24
#define KEY_FN 37

static unsigned key_for(uint32_t c, bool *shift, bool *fn)
{
	static const char letters[] = "qwertyu op  asdfghjkl i  zxcvbnm  ."; /* by place */
	static const char above[] = "1234567890*-@!?/\\()+=:;  <>\"'[]#%&,";
	static const struct {
		uint32_t key;
		uint8_t place;
	} others[] = {
		{GN_KEY_ENTER, 23}, {GN_KEY_BACKSPACE, 35}, {GN_KEY_ESCAPE, 36}, {' ', 38}, {GN_KEY_TAB, 39}, {GN_KEY_LIGHT, 40},
		{GN_KEY_DARKER, 41}, {GN_KEY_BRIGHTER, 42}, {GN_KEY_KEYBOARD, 43}, {GN_KEY_UP, 60}, {GN_KEY_DOWN, 61},
		{GN_KEY_LEFT, 62}, {GN_KEY_RIGHT, 63}, {0x131, 7}, {0x11F, 10}, {0xFC, 11}, {0x15F, 21}, {0xF6, 32}, {0xE7, 33},
	};
	const char *at;

	*shift = *fn = false;
	for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
		if (others[i].key == c) {
			return others[i].place;
		}
	}
	*shift = c >= 'A' && c <= 'Z';
	if (c < 0x7F && (at = strchr(letters, (int)(*shift ? c + 0x20 : c)))) {
		return (unsigned)(at - letters);
	}
	*fn = true;
	at = c < 0x7F ? strchr(above, (int)c) : NULL;
	assert(at);
	return (unsigned)(at - above);
}

#endif
