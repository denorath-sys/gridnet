/* SPDX-License-Identifier: GPL-3.0-only */
/* A Bluetooth keyboard without Bluetooth: several kinds of them, what stands on each key, somebody who
 * types, and descriptions and reports that make no sense. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hid.h"
#include "text.h"
#include "ui.h"

static uint32_t state = 1;

static uint32_t rnd(uint32_t n)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % n;
}

/* ------------------------------- the keyboards ----------------------------- */

/* As in the appendix of the HID specification, without report numbers. */
static const uint8_t simple[] = {
	0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08,
	0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02,
	0x95, 0x01, 0x75, 0x03, 0x91, 0x01, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65,
	0x81, 0x00, 0xC0,
};

/* A mouse in front with number 1, keys as a list with 2, sound keys with 3, and all keys as bits with 4;
 * Shift behind them, and listed one by one. */
static const uint8_t many[] = {
	0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01,
	0x95, 0x08, 0x81, 0x02, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x75, 0x08, 0x95, 0x02, 0x81, 0x06, 0xC0, /* the mouse */
	0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x02, 0xA4, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01,
	0x95, 0x08, 0x81, 0x02, 0xB4, 0x05, 0x07, 0x75, 0x08, 0x95, 0x05, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x19, 0x00, 0x2A, 0xFF, 0x00,
	0x81, 0x00, 0xC0, /* the list */
	0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x03, 0x19, 0x00, 0x2A, 0x3C, 0x02, 0x15, 0x00, 0x26, 0x3C, 0x02, 0x95, 0x01,
	0x75, 0x10, 0x81, 0x00, 0xC0, /* the sound */
	0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x04, 0x05, 0x07, 0x19, 0x04, 0x29, 0x73, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01,
	0x95, 0x70, 0x81, 0x02, 0x09, 0xE0, 0x09, 0xE1, 0x09, 0xE2, 0x09, 0xE3, 0x0B, 0xE4, 0x00, 0x07, 0x00, 0x09, 0xE5, 0x09,
	0xE6, 0x09, 0xE7, 0x95, 0x08, 0x81, 0x02, 0xC0, /* the bits */
};

enum { SIMPLE, LIST, BITS, KINDS };

static struct gn_hid h;
static int64_t now;
static bool down[256];
static uint32_t got[400];
static unsigned got_count, got_again;

static void take(void *ctx, uint32_t key, bool repeated)
{
	assert(ctx == &h && key && got_count < 400);
	got[got_count++] = key;
	got_again += repeated;
}

static void report(unsigned kind)
{
	uint8_t data[32] = {0};
	unsigned n = 0;

	for (unsigned i = 0; i < 8; i++) {
		data[kind == BITS ? 14 : 0] |= (uint8_t)(down[0xE0 + i] << i);
	}
	if (kind == BITS) {
		for (unsigned i = 4; i < 0x74; i++) {
			data[(i - 4) / 8] |= (uint8_t)(down[i] << (i - 4) % 8);
		}
		gn_hid_report(&h, 4, data, 15, now, take, &h);
		return;
	}
	for (unsigned i = 1; i < 0xE0; i++) {
		if (down[i]) {
			assert(n < 6);
			data[(kind == SIMPLE ? 2 : 1) + n++] = (uint8_t)i;
		}
	}
	gn_hid_report(&h, kind == SIMPLE ? 0 : 2, data, kind == SIMPLE ? 8 : 6, now, take, &h);
}

static void set(unsigned kind, unsigned key, bool to)
{
	down[key] = to;
	report(kind);
}

static void run(int ms)
{
	while (ms--) {
		now++;
		assert(gn_hid_next(&h) >= now || gn_hid_next(&h) == now - 1);
		gn_hid_run(&h, now, take, &h);
	}
}

static void begin(unsigned kind)
{
	struct gn_hid_map map;

	assert(kind == SIMPLE ? gn_hid_read(&map, simple, sizeof(simple)) : gn_hid_read(&map, many, sizeof(many)));
	assert(map.count == (kind == SIMPLE ? 2 : 4));
	gn_hid_init(&h, &map);
	memset(down, 0, sizeof(down));
	got_count = got_again = 0;
}

/* ---------------------------------- layout --------------------------------- */

/* The keys from A to the one right of Alt, as the specification numbers them. In these texts _ is
 * nothing, unless there is a quote before it, and E X B T Enter, Escape, Backspace and Tab with a quote. */
static const char *const layout[4] = {
	"abcdefghıjklmnopqrstuvwxyz1234567890`E`X`B`T *-ğü,,şi\"öç.",
	"ABCDEFGHIJKLMNOPQRSTUVWXYZ!'^+%&/()=`E`X`B`T ?`_ĞÜ;;Şİé" "ÖÇ:",
	"æ_______i_______@_ß_______>£#$½_{[]}____ \\|¨~````´'<___",
	"ABCDEFGHIJKLMNOPQRSTUVWXYZ1234567890`E`X`B`T *-ĞÜ,,Şİ\"ÖÇ.",
};

static uint32_t expected(const uint8_t **p, const uint8_t *end)
{
	static const char names[] = "EXBT_`";
	static const uint32_t keys[] = {GN_KEY_ENTER, GN_KEY_ESCAPE, GN_KEY_BACKSPACE, GN_KEY_TAB, '_', '`'};
	const uint32_t c = gn_text_next(p, end);

	return c == '`' ? keys[strchr(names, (int)gn_text_next(p, end)) - names] : c == '_' ? 0 : c;
}

static void press(unsigned kind, unsigned key, uint32_t want)
{
	got_count = 0;
	set(kind, key, true);
	set(kind, key, false);
	if (got_count != (want != 0) || (want && got[0] != want)) {
		printf("kind %u key %02x: %u, %x and not %x\n", kind, key, got_count, (unsigned)got[0], (unsigned)want);
		assert(false);
	}
}

static void keys_are_right(unsigned kind)
{
	static const uint8_t held[] = {0, 0xE1, 0xE6, 0};
	static const uint32_t others[][2] = {
		{0x3A, GN_KEY_LIGHT}, {0x3B, GN_KEY_DARKER}, {0x3C, GN_KEY_BRIGHTER}, {0x3D, 0}, {0x4C, 0}, {0x4F, GN_KEY_RIGHT},
		{0x50, GN_KEY_LEFT}, {0x51, GN_KEY_DOWN}, {0x52, GN_KEY_UP}, {0x53, 0}, {0x54, '/'}, {0x55, '*'}, {0x56, '-'}, {0x57, '+'},
		{0x58, GN_KEY_ENTER}, {0x59, '1'}, {0x61, '9'}, {0x62, '0'}, {0x63, ','}, {0x64, '<'}, {0x65, 0},
	};
	bool there[0x200] = {false};

	for (unsigned layer = 0; layer < 4; layer++) {
		const uint8_t *p = (const uint8_t *)layout[layer], *const end = p + strlen(layout[layer]);

		begin(kind);
		if (layer == 3) {
			press(kind, 0x39, 0);
		} else if (held[layer]) {
			set(kind, held[layer], true);
		}
		for (unsigned key = 4; key <= 0x38; key++) {
			const uint32_t want = expected(&p, end);

			press(kind, key, want);
			assert(want < 0x80 || want >= 0xF700 || gn_text_cell(want) != '?'); /* the display has it */
			there[want < 0x200 ? want : 0] = true;
		}
		assert(p == end);
	}
	begin(kind);
	for (size_t i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
		press(kind, others[i][0], others[i][1]);
	}
	set(kind, 0xE5, true);
	press(kind, 0x64, '>');
	set(kind, 0xE5, false);
	set(kind, 0xE6, true);
	press(kind, 0x64, '|');
	set(kind, 0xE6, false);
	/* A command of some computer types nothing. */
	for (unsigned i = 0xE0; i < 0xE8; i++) {
		if (i != 0xE1 && i != 0xE5 && i != 0xE6) {
			set(kind, i, true);
			press(kind, 4, 0);
			press(kind, 0x2A, 0);
			set(kind, i, false);
		}
	}
	/* Caps Lock once more, and with Shift: small letters. */
	press(kind, 0x39, 0);
	set(kind, 0xE1, true);
	press(kind, 0x0C, 0x131);
	press(kind, 0x1E, '!');
	set(kind, 0xE1, false);
	press(kind, 0x39, 0);
	press(kind, 0x0C, 0x131);
	for (unsigned c = 0x20; c < 0x7F; c++) { /* as with our own keyboard */
		assert(there[c]);
	}
}

/* ---------------------------------- typing --------------------------------- */

static void typing(unsigned kind)
{
	begin(kind);
	/* Fast: the next is down before the last is up. */
	set(kind, 0x10, true);
	set(kind, 0x08, true);
	set(kind, 0x10, false);
	set(kind, 0x15, true);
	set(kind, 0x08, false);
	set(kind, 0x15, false);
	assert(got_count == 3 && got[0] == 'm' && got[1] == 'e' && got[2] == 'r');
	got_count = 0;
	/* Shift and the letter in one report. */
	down[0xE1] = true;
	set(kind, 0x04, true);
	assert(got_count == 1 && got[0] == 'A');
	run(3000); /* letters do not repeat */
	report(kind); /* the same again says nothing */
	assert(got_count == 1);
	down[0xE1] = false;
	set(kind, 0x04, false);
	got_count = 0;
	set(kind, 0x2A, true);
	run(399);
	assert(got_count == 1 && !got_again);
	run(301);
	assert(got_count == 8 && got_again == 7 && got[7] == GN_KEY_BACKSPACE);
	set(kind, 0x04, true); /* another one ends that */
	got_count = 0;
	run(1000);
	assert(!got_count);
	set(kind, 0x51, true);
	set(kind, 0x04, false);
	run(1000);
	assert(got_count > 10);
	gn_hid_init(&h, NULL); /* it has gone */
	got_count = 0;
	run(1000);
	report(kind);
	assert(!got_count && gn_hid_next(&h) == INT64_MAX);
	if (kind != BITS) { /* too many at once: it does not know which, and nothing changes */
		uint8_t data[8] = {0, 0, 1, 1, 1, 1, 1, 1};

		begin(kind);
		set(kind, 0x04, true);
		data[1] = kind == LIST;
		gn_hid_report(&h, kind == LIST ? 2 : 0, data, kind == LIST ? 6 : 8, now, take, &h);
		set(kind, 0x04, true);
		assert(got_count == 1);
	}
}

/* The same key in two reports of one keyboard. */
static void two_reports(void)
{
	const uint8_t none[15] = {0};

	begin(LIST);
	set(LIST, 0x51, true);
	report(BITS);
	assert(got_count == 1);
	gn_hid_report(&h, 2, none, 6, now, take, &h);
	run(500);
	assert(got_count > 1); /* it is still down in the other */
	gn_hid_report(&h, 4, none, 15, now, take, &h);
	got_count = 0;
	run(500);
	gn_hid_report(&h, 1, (const uint8_t[]){7, 4, 4}, 3, now, take, &h); /* the mouse */
	gn_hid_report(&h, 3, (const uint8_t[]){0xE9, 0}, 2, now, take, &h);
	gn_hid_report(&h, 9, (const uint8_t[]){4, 4}, 2, now, take, &h);
	assert(!got_count);
}

/* ---------------------------------- nonsense ------------------------------- */

static void nonsense(unsigned rounds)
{
	unsigned good = 0;

	assert(!gn_hid_read(&h.map, NULL, 0));
	assert(!gn_hid_read(&h.map, many, 37)); /* only the mouse */
	assert(!gn_hid_read(&h.map, (const uint8_t[]){0xA4, 0xA4, 0xA4, 0xA4, 0xA4}, 5));
	assert(!gn_hid_read(&h.map, (const uint8_t[]){0xB4}, 1));
	for (unsigned i = 0; i < rounds; i++) {
		static const uint8_t items[] = {0x05, 0x15, 0x25, 0x75, 0x95, 0x85, 0x09, 0x19, 0x29, 0x81, 0x81, 0xA4, 0xB4, 0xA1, 0xC0, 0xFE,
						0x07, 0x16, 0x77, 0x97, 0x0B, 0x1B, 0x2B, 0x26};
		size_t len = rnd(120);
		uint8_t *text = malloc(len + sizeof(many)), *data;
		struct gn_hid_map map;

		if (rnd(2)) {
			len = sizeof(many);
			memcpy(text, many, len);
			for (unsigned k = 1 + rnd(4); k; k--) {
				text[rnd((uint32_t)len)] = (uint8_t)rnd(256);
			}
			len -= rnd(3) ? 0 : rnd((uint32_t)len);
		} else {
			for (size_t k = 0; k < len; k++) {
				text[k] = rnd(2) ? items[rnd(sizeof(items))] : (uint8_t)(rnd(3) ? rnd(9) : rnd(256));
			}
		}
		text = realloc(text, len + 1); /* so that the sanitizer sees the end */
		memmove(text + 1, text, len);
		if (gn_hid_read(&map, text + 1, len)) {
			good++;
			gn_hid_init(&h, &map);
			for (unsigned k = 0; k < 20; k++) {
				len = rnd(20);
				data = malloc(len + 1);
				for (size_t j = 0; j < len; j++) {
					data[j] = (uint8_t)rnd(256);
				}
				got_count = 0;
				gn_hid_report(&h, rnd(2) ? map.field[0].report : (uint8_t)rnd(5), data, len, now, take, &h);
				free(data);
				got_count = 0;
				run((int)rnd(3) * 200);
			}
		}
		free(text);
	}
	assert(good > rounds / 10);
}

int main(int argc, char **argv)
{
	state = argc > 1 ? (uint32_t)atoi(argv[1]) : 1;
	for (unsigned kind = 0; kind < KINDS; kind++) {
		keys_are_right(kind);
		typing(kind);
	}
	two_reports();
	nonsense(60000);
	printf("stress_hid: ok\n");
	return 0;
}
