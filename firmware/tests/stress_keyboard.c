/* SPDX-License-Identifier: GPL-3.0-only */
/* The keyboard: what stands on each key, and somebody who types over a wire that loses
 * and damages bytes. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "keyboard.h"
#include "text.h"

static uint32_t state = 1;
static struct gn_keyboard k;
static int64_t now;

static uint32_t rnd(uint32_t n)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % n;
}

/* ------------------------------ the controller ----------------------------- */

static struct {
	bool down[GN_KEYBOARD_KEYS];
	int64_t again;
	unsigned bad; /* one of so many bytes is lost or damaged; 0 is none */
} controller;

static uint32_t got[16];
static unsigned got_count;

static void take(uint32_t key)
{
	if (key) {
		assert(got_count < 16);
		got[got_count++] = key;
	}
}

static void report(unsigned key)
{
	const uint8_t first = (uint8_t)(0x80 | (controller.down[key] ? 0x40 : 0) | key), both[2] = {first, (uint8_t)~first};

	for (int i = 0; i < 2; i++) {
		uint8_t byte = both[i];

		if (controller.bad && !rnd(controller.bad)) {
			if (rnd(2)) {
				continue;
			}
			byte = (uint8_t)(byte ^ 1u << rnd(8));
		}
		take(gn_keyboard_push(&k, byte, now));
	}
}

static void set(unsigned key, bool down)
{
	controller.down[key] = down;
	report(key);
}

static void run(int ms)
{
	while (ms--) {
		now++;
		if (now >= controller.again) {
			controller.again = now + 100;
			for (unsigned i = 0; i < GN_KEYBOARD_KEYS; i++) {
				if (controller.down[i]) {
					report(i);
				}
			}
		}
		if (now % 5 == 0) {
			take(gn_keyboard_run(&k, now));
		}
	}
}

/* ---------------------------------- layout --------------------------------- */

/* As docs/keyboard.md has it. In these texts: ^ v < > are the arrows, E Enter, B Backspace, T Tab,
 * X Escape, L - + the light, K that of the keys, and . nothing; if there is a quote before them. */
#define SHIFT_AT 24
#define FN_AT 37
#define REST "`X`. `T`L`-`+`K789/456*123-0.`E+`^`v`<`>"
static const char *const layout[4] = {
	"qwertyuıopğüasdfghjklşi`E`.zxcvbnmöç.`B" REST,
	"QWERTYUIOPĞÜASDFGHJKLŞİ`E`.ZXCVBNMÖÇ,`B" REST,
	"1234567890*-@!?/\\()+=:;`E`.<>\"'[]#%&,`B`X`. `T`L`-`+`K7`^9/`<5`>*1`v3-0.`E+`^`v`<`>",
	"123$567890*-@!?|``()+=:;`E`.^~\"'{}#%&_`B`X`. `T`L`-`+`K7`^9/`<5`>*1`v3-0.`E+`^`v`<`>",
};

static uint32_t expected(const uint8_t **p, const uint8_t *end)
{
	static const char names[] = "^v<>EBTXL-+K.`";
	static const uint32_t keys[] = {GN_KEY_UP, GN_KEY_DOWN, GN_KEY_LEFT, GN_KEY_RIGHT, GN_KEY_ENTER, GN_KEY_BACKSPACE,
					GN_KEY_TAB, GN_KEY_ESCAPE, GN_KEY_LIGHT, GN_KEY_DARKER, GN_KEY_BRIGHTER,
					GN_KEY_KEYBOARD, 0, '`'};
	const uint32_t c = gn_text_next(p, end);

	return c == '`' ? keys[strchr(names, (int)gn_text_next(p, end)) - names] : c;
}

static void keys_are_right(void)
{
	bool there[0x200] = {false};

	for (unsigned layer = 0; layer < 4; layer++) {
		const uint8_t *p = (const uint8_t *)layout[layer], *const end = p + strlen(layout[layer]);

		gn_keyboard_init(&k);
		if (layer & 1) {
			set(SHIFT_AT, true);
		}
		if (layer & 2) {
			set(FN_AT, true);
		}
		for (unsigned key = 0; key < GN_KEYBOARD_KEYS; key++) {
			const uint32_t want = expected(&p, end);

			if (key == SHIFT_AT || key == FN_AT) {
				continue;
			}
			got_count = 0;
			set(key, true);
			set(key, false);
			if (got_count != 1 || got[0] != want) {
				printf("layer %u key %u: %x and not %x\n", layer, key, (unsigned)got[0], (unsigned)want);
				assert(false);
			}
			if (want < 0x200) {
				there[want] = true;
			}
		}
		assert(p == end);
		memset(controller.down, 0, sizeof(controller.down));
	}
	/* Nothing that a Forth program or a Turkish text needs is missing. */
	for (unsigned c = 0x20; c < 0x7F; c++) {
		assert(there[c]);
	}
	for (const uint8_t *p = (const uint8_t *)"çğıöşüÇĞİÖŞÜ", *end = p + strlen((const char *)p); p < end;) {
		assert(there[gn_text_next(&p, end)]);
	}
}

/* ---------------------------------- typing --------------------------------- */

static void repeating(void)
{
	gn_keyboard_init(&k);
	got_count = 0;
	set(60, true); /* the stick up */
	run(390);
	assert(got_count == 1);
	run(300);
	assert(got_count >= 6 && got_count <= 8 && got[5] == GN_KEY_UP);
	set(60, false);
	got_count = 0;
	run(2000);
	assert(got_count == 0);
	set(12, true); /* a letter does not */
	run(3000);
	assert(got_count == 1 && got[0] == 'a');
	set(35, true); /* the last one repeats, although the first is let go */
	set(12, false);
	run(500);
	assert(got_count >= 3 && got[got_count - 1] == GN_KEY_BACKSPACE);
	/* The controller falls silent, as if its cable were pulled. */
	memset(controller.down, 0, sizeof(controller.down));
	got_count = 0;
	run(700);
	got_count = 0;
	run(2000);
	assert(got_count == 0);
	set(12, true);
	assert(got_count == 1 && got[0] == 'a');
	set(12, false);
}

/* Fast, with the next key down before the last is up. */
static unsigned typing(unsigned rounds, unsigned bad)
{
	static const uint8_t keys[] = {0, 1, 2, 3, 12, 13, 25, 26, 27};
	static const char what[] = "qweraszxc", big[] = "QWERASZXC";
	unsigned wrong = 0;
	int last = -1;

	gn_keyboard_init(&k);
	controller.bad = bad;
	for (unsigned i = 0; i < rounds; i++) {
		int next = (int)rnd(9);
		const bool shift = !rnd(5);

		if (next == last) {
			next = (next + 1) % 9;
		}
		if (shift) {
			set(SHIFT_AT, true);
			run(20);
		}
		got_count = 0;
		set(keys[next], true);
		if (last >= 0) {
			run((int)rnd(30));
			set(keys[last], false);
		}
		run(30 + (int)rnd(50));
		if (shift) {
			set(SHIFT_AT, false);
			run(10);
		}
		wrong += got_count != 1 || got[0] != (uint32_t)(shift ? big : what)[next];
		last = next;
		if (bad && !rnd(100)) { /* a pause heals everything */
			set(keys[last], false);
			last = -1;
			controller.bad = 0;
			run(800);
			got_count = 0;
			set(keys[4], true);
			assert(got_count == 1 && got[0] == 'a');
			set(keys[4], false);
			controller.bad = bad;
		}
	}
	controller.bad = 0;
	memset(controller.down, 0, sizeof(controller.down));
	return wrong;
}

int main(int argc, char **argv)
{
	if (argc > 1) {
		state = (uint32_t)atoi(argv[1]);
	}
	keys_are_right();
	repeating();
	assert(typing(20000, 0) == 0);

	const unsigned wrong = typing(100000, 1000);

	assert(wrong > 0 && wrong < 1000);
	/* Noise is no key, or a rare one. */
	unsigned noise = 0;
	for (unsigned i = 0; i < 1000000; i++) {
		const uint32_t c = gn_keyboard_push(&k, (uint8_t)rnd(256), now++);

		assert(c <= 0xFF || c == 0x11E || c == 0x11F || c == 0x130 || c == 0x131 || c == 0x15E || c == 0x15F ||
		       (c >= GN_KEY_UP && c <= GN_KEY_KEYBOARD));
		noise += c != 0;
	}
	assert(noise < 1000000 / 256);
	printf("stress_keyboard: ok; %u of 100000 letters wrong if one of 1000 bytes is\n", wrong);
	return 0;
}
