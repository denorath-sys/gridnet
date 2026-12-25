/* SPDX-License-Identifier: GPL-3.0-only */
/* A stand-in for the display: the parts of the RA8875 that the driver uses, as its data
 * sheet describes them. It stops the test if it is used in a way that the sheet forbids. */
#ifndef RA8875_H
#define RA8875_H
#include <assert.h>
#include <string.h>

#include "display.h"
#include "../src/display/font.h"

enum panel_fault {
	PANEL_WELL,
	PANEL_RESTARTED, /* the power failed for a moment: it works, with nothing set */
	PANEL_GONE,      /* no wire: reads 0xFF */
	PANEL_DEAD,      /* reads 0 */
	PANEL_HANGS,     /* always busy */
};

static struct {
	uint8_t reg[256], selected, dot[480][800];
	bool held;             /* in reset */
	bool asleep;
	unsigned since_power;  /* ms, since its register 1 was written */
	unsigned since_reset;  /* ms */
	unsigned since_pll;    /* ms */
	unsigned busy;         /* questions until it is not */
	bool expanding;
	unsigned x, y;         /* the next dot of that */
	char said[15][49];     /* with its own font, twice as large */
	enum panel_fault fault;
	unsigned long bytes, transfers, reads;
	uint32_t random;
} panel;

static unsigned panel_random(unsigned n)
{
	panel.random = panel.random * 1103515245u + 12345u;
	return (panel.random >> 16) % n;
}

static unsigned panel_word(uint8_t low)
{
	return panel.reg[low] | (unsigned)panel.reg[low + 1] << 8;
}

static uint8_t panel_colour(uint8_t red)
{
	assert(panel.reg[red] < 8 && panel.reg[red + 1] < 8 && panel.reg[red + 2] < 4);
	return (uint8_t)(panel.reg[red] << 5 | panel.reg[red + 1] << 2 | panel.reg[red + 2]);
}

static void panel_restart(void)
{
	memset(panel.reg, 0, sizeof(panel.reg));
	panel.reg[0x88] = 7;
	panel.reg[0x89] = 3;
	for (unsigned i = 0; i < sizeof(panel.dot); i++) {
		panel.dot[i / 800][i % 800] = (uint8_t)panel_random(256);
	}
	memset(panel.said, 0, sizeof(panel.said));
	panel.expanding = panel.asleep = false;
	panel.busy = 0;
}

static void panel_reset(void *ctx, bool active)
{
	(void)ctx;
	if (active) {
		const bool asleep = panel.asleep;

		panel_restart();
		panel.asleep = asleep; /* its data sheet does not say that this wakes it up */
		if (panel.fault == PANEL_RESTARTED) {
			panel.fault = PANEL_WELL;
		}
	} else {
		assert(panel.held && panel.since_reset >= 1);
	}
	panel.held = active;
	panel.since_reset = 0;
}

static void panel_wait(void *ctx, unsigned ms)
{
	(void)ctx;
	panel.since_reset += ms;
	panel.since_pll += ms;
	panel.since_power += ms;
}

static void panel_bte(void)
{
	const unsigned x = panel_word(0x58), y = panel_word(0x5A), width = panel_word(0x5C), height = panel_word(0x5E);

	assert(panel.reg[0x01] == 0x80 && panel.reg[0x10] == 0 && panel.reg[0x40] == 0 && panel.reg[0x41] == 0);
	assert(width && height && x + width <= 800 && y + height <= 480);
	if (panel.reg[0x51] == 0x78) {
		panel.expanding = true;
		panel.x = panel.y = 0;
		return;
	}
	assert(panel.reg[0x51] == 0x52 && panel_word(0x54) == x && panel_word(0x56) == y);
	for (unsigned i = 0; i < width * height; i++) {
		panel.dot[y + i / width][x + i % width] ^= 0xFF;
	}
	panel.busy = 1 + panel_random(5);
	panel.reg[0x50] = 0;
}

static void panel_expand(uint8_t bits)
{
	const unsigned width = panel_word(0x5C);

	assert(panel.expanding);
	for (int i = 7; i >= 0 && panel.x < width; i--, panel.x++) {
		panel.dot[panel_word(0x5A) + panel.y][panel_word(0x58) + panel.x] = panel_colour(bits >> i & 1 ? 0x63 : 0x60);
	}
	if (panel.x == width) {
		panel.x = 0;
		panel.busy = panel_random(4); /* it is still writing */
		if (++panel.y == panel_word(0x5E)) {
			panel.expanding = false;
			panel.reg[0x50] = 0;
		}
	}
}

/* A character of its own font, at 32 pixels a row. We do not have its shapes, so ours are
 * stretched. */
static void panel_type(uint8_t c)
{
	const unsigned x = panel_word(0x2A), y = panel_word(0x2C), column = (x - 16) / 16, row = y / 32;
	uint8_t rows[19] = {0};

	assert(panel.reg[0x21] == 0 && panel.reg[0x22] == 5 && panel.reg[0x2F] == 0);
	assert(x >= 16 && x % 16 == 0 && y % 32 == 0 && column < 48 && row < 15 && c >= 0x20 && c < 0x7F);
	panel.said[row][column] = (char)c;
	if (c > 0x20) {
		const uint32_t index = gn_font_index[c - 0x21];
		const uint8_t *next = gn_font_rows + (index >> 19);

		for (unsigned i = 0; i < 19; i++) {
			rows[i] = index >> i & 1 ? *next++ : i ? rows[i - 1] : 0;
		}
	}
	for (unsigned i = 0; i < 32 * 16; i++) {
		panel.dot[y + i / 16][x + i % 16] = panel_colour(rows[i / 16 * 19 / 32] >> (7 - i % 16 / 2) & 1 ? 0x63 : 0x60);
	}
	panel.reg[0x2A] = (uint8_t)(x + 16);
	panel.reg[0x2B] = (uint8_t)((x + 16) >> 8);
	panel.busy = 1 + panel_random(3);
}

static void panel_write(void *ctx, bool fast, const uint8_t *data, size_t len)
{
	(void)ctx;
	panel.bytes += len;
	panel.transfers++;
	if (panel.fault != PANEL_WELL) {
		return;
	}
	assert(!panel.held && panel.since_reset >= 1 && len >= 2);
	/* The clock is fast enough, and steady. */
	assert(!fast || (panel.reg[0x88] == 11 && panel.reg[0x89] == 2));
	assert((panel.reg[0x88] == 7 && panel.reg[0x89] == 3) || panel.since_pll >= 1);
	assert(!panel.busy);
	if (data[0] == 0x80) {
		assert(len == 2);
		panel.selected = data[1];
		return;
	}
	assert(data[0] == 0x00);
	if (panel.selected == 0x02 && panel.reg[0x40] == 0x80) {
		assert(len == 2);
		panel_type(data[1]);
		return;
	}
	if (panel.selected == 0x02) {
		for (size_t i = 1; i < len; i++) {
			assert(!panel.busy || i == 1);
			panel_expand(data[i]);
		}
		assert(!panel.x); /* whole rows */
		return;
	}
	assert(len == 2 && !panel.expanding);
	assert(!panel.asleep || (panel.selected == 0x01 && data[1] == 0));
	assert(panel.selected == 0x01 || panel.reg[0x01] || panel.since_power >= 10);
	if (panel.selected == 0x01) {
		/* Section 6-1-2-3: the backlight, the clock, the picture, 100 ms, asleep. */
		assert(data[1] == 0x80 || data[1] == 0 || data[1] == 0x02);
		if (data[1] == 0x02) {
			assert(!fast && panel.reg[0x88] == 7 && panel.reg[0x89] == 3 && panel.reg[0x8A] == 0);
			assert(panel.reg[0x01] == 0 && panel.since_power >= 100);
		}
		panel.asleep = data[1] == 0x02;
		panel.since_power = 0;
	}
	panel.reg[panel.selected] = data[1];
	switch (panel.selected) {
	case 0x88:
	case 0x89:
		panel.since_pll = 0;
		break;
	case 0x50:
		assert(data[1] == 0x80);
		panel_bte();
		break;
	case 0x8E:
		assert(data[1] == 0x80 && panel_word(0x14) == 99 && panel_word(0x19) == 479);
		memset(panel.dot, panel_colour(0x60), sizeof(panel.dot));
		memset(panel.said, 0, sizeof(panel.said));
		panel.busy = 1000 + panel_random(1000);
		break;
	default:
		break;
	}
}

static uint8_t panel_read(void *ctx, uint8_t first)
{
	(void)ctx;
	panel.reads++;
	if (panel.asleep) {
		return 0; /* what it answers then is not in the sheet; hardly what somebody hopes for */
	}
	if (panel.fault == PANEL_GONE || panel.fault == PANEL_DEAD) {
		return panel.fault == PANEL_GONE ? 0xFF : 0;
	}
	if (first == 0xC0) {
		if (panel.fault == PANEL_HANGS) {
			return 0xC0;
		}
		if (panel.busy) {
			panel.busy--;
			return 0xC0;
		}
		return panel.expanding ? 0x40 : 0;
	}
	assert(first == 0x40 && !panel.busy);
	return panel.reg[panel.fault == PANEL_WELL ? panel.selected : 0x89];
}

static const struct gn_display_host panel_host = {NULL, panel_reset, panel_wait, panel_write, panel_read};

/* 1 to GN_LIGHT_LEVELS, 0 if dark. */
static unsigned panel_brightness(void)
{
	const uint8_t duty = panel.reg[0x8B];

	return panel.reg[0x8A] != 0x8A ? 0 : duty < 10 ? 1 : duty < 30 ? 2 : duty < 100 ? 3 : duty < 200 ? 4 : 5;
}

/* The colour of a dot of a cell; found in another way than the driver's. */
static uint8_t panel_expects(const struct gn_palette *p, uint8_t cell, unsigned look, unsigned x, unsigned y, bool cursor)
{
	const uint8_t back = look == GN_LOOK_INVERSE ? p->ink[0] : p->back;
	const uint8_t ink = look == GN_LOOK_INVERSE ? p->back : p->ink[look];
	uint8_t dots = 0;

	if ((cell > 0x20 && cell < 0x7F) || cell > 0xA0) {
		const uint32_t index = gn_font_index[cell < 0x7F ? cell - 0x21 : cell - 0xA1 + 94];
		const uint8_t *next = gn_font_rows + (index >> 19);

		for (unsigned i = 0; i <= y; i++) {
			if (index >> i & 1) {
				dots = *next++;
			}
		}
	}
	const uint8_t colour = x >= 1 && x <= 8 && dots >> (8 - x) & 1 ? ink : back;
	return cursor && y >= 16 ? (uint8_t)~colour : colour;
}

/* What somebody reads there: the character of a cell, whatever its colours. */
static inline uint8_t panel_cell(unsigned column, unsigned row)
{
	uint8_t (*const dot)[800] = &panel.dot[2 + row * GN_CELL_HEIGHT];
	const unsigned left = column * GN_CELL_WIDTH;
	static const struct gn_palette ink_only = {0, {1, 1, 1}};

	for (unsigned c = 0x20; c < 256; c++) {
		bool same = c < 0x7F || c > 0xA0;

		for (unsigned y = 0; same && y < GN_CELL_HEIGHT; y++) {
			for (unsigned x = 1; same && x < GN_CELL_WIDTH; x++) {
				/* Its first column is empty; the cursor turns the last rows around. */
				same = (dot[y][left + x] != dot[y][left]) == panel_expects(&ink_only, (uint8_t)c, 1, x, y, false);
			}
		}
		if (same) {
			return (uint8_t)c;
		}
	}
	return 0;
}

static inline void panel_line(unsigned row, char text[81])
{
	for (unsigned x = 0; x < 80; x++) {
		const uint8_t c = panel_cell(x, row);

		text[x] = (char)(c ? c : 0x7F);
	}
	text[80] = 0;
}

/* The same for what gn_display_say() has written. */
static inline bool panel_says(const char *text)
{
	for (unsigned y = 0; y < 15; y++) {
		if (strstr(panel.said[y], text)) {
			return true;
		}
	}
	return false;
}

static inline bool panel_shows(const char *text)
{
	char line[81];

	for (unsigned y = 0; y < GN_UI_HEIGHT; y++) {
		panel_line(y, line);
		if (strstr(line, text)) {
			return true;
		}
	}
	return false;
}

#endif
