/* SPDX-License-Identifier: GPL-3.0-only */
/* Numbers of registers and steps are from the RA8875's data sheet, version 2.1. */
#include "display.h"

#include "font.h"

#define TOP ((480u - GN_UI_HEIGHT * GN_CELL_HEIGHT) / 2)
#define CURSOR_TOP 16
#define CURSOR_HEIGHT 3

/* What a transfer starts with. */
enum { WRITE_DATA = 0x00, READ_DATA = 0x40, SELECT = 0x80, READ_STATUS = 0xC0 };

enum {
	POWER = 0x01,
	MEMORY = 0x02,
	FONT_SIZE = 0x22,
	FONT_X = 0x2A, /* low byte first, then the same of y */
	MODE = 0x40,
	BTE_CONTROL = 0x50,
	BTE_OPERATION = 0x51,
	BTE_SOURCE = 0x54, /* x, y, each low byte first; then the same of the destination, width, height */
	BACK_COLOUR = 0x60, /* red, green, blue; then the same of the foreground */
	PLL_INPUT = 0x88,
	PLL_DIVIDER,
	PWM_CONTROL = 0x8A,
	PWM_DUTY = 0x8B,
	CLEAR = 0x8E,
};

enum { MEMORY_BUSY = 0x80, BTE_BUSY = 0x40 }; /* in the status */

/* One bit a dot from us, starting with bit 7; and turning over every bit that is there. */
enum { EXPAND = 0x78, INVERT = 0x52 };

#define PLL_BY_4 0x02

/* The timing is that of the module's maker, but a system clock of 20 MHz * 12 / 4 = 60 MHz,
 * as the data sheet of the module allows no more. */
static const uint8_t settings[][2] = {
	{PLL_INPUT, 11}, {PLL_DIVIDER, PLL_BY_4},
	{0x10, 0x00}, /* 256 colours */
	{0x04, 0x81}, /* a dot takes two clocks */
	{0x14, 99}, {0x15, 0}, {0x16, 3}, {0x17, 3}, {0x18, 11}, /* 800 dots, and what is around them */
	{0x19, 0xDF}, {0x1A, 1}, {0x1B, 32}, {0x1C, 0}, {0x1D, 22}, {0x1E, 0}, {0x1F, 1}, /* 480 rows */
	{0x30, 0}, {0x31, 0}, {0x32, 0}, {0x33, 0}, {0x34, 0x1F}, {0x35, 3}, {0x36, 0xDF}, {0x37, 1}, /* all of it */
	{PWM_CONTROL, 0x00}, /* dark */
	{POWER, 0x80}, /* on */
};

static void select(struct gn_display *d, uint8_t number)
{
	const uint8_t bytes[2] = {SELECT, number};
	d->host.write(d->host.ctx, d->fast, bytes, sizeof(bytes));
}

static void set(struct gn_display *d, uint8_t number, uint8_t value)
{
	const uint8_t bytes[2] = {WRITE_DATA, value};
	select(d, number);
	d->host.write(d->host.ctx, d->fast, bytes, sizeof(bytes));
}

static uint8_t get(struct gn_display *d, uint8_t number)
{
	select(d, number);
	return d->host.read(d->host.ctx, READ_DATA);
}

/* The slowest is clearing the display, some 10 ms; a question takes 2 us or more. If the
 * display hangs, nothing more is sent to it until the next gn_display_init(). */
static void until_idle(struct gn_display *d, uint8_t busy)
{
	for (unsigned i = 0; i < 20000 && !d->lost; i++) {
		if (!(d->host.read(d->host.ctx, READ_STATUS) & busy)) {
			return;
		}
	}
	d->lost = true;
}

bool gn_display_init(struct gn_display *d, const struct gn_display_host *host)
{
	*d = (struct gn_display){.host = *host, .x = GN_UI_WIDTH};
	host->reset(host->ctx, true);
	host->wait(host->ctx, 10);
	host->reset(host->ctx, false);
	host->wait(host->ctx, 20);
	/* It may be asleep, and its data sheet does not say that a reset ends that. */
	set(d, POWER, 0x00);
	host->wait(host->ctx, 10);
	for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); i++) {
		set(d, settings[i][0], settings[i][1]);
		host->wait(host->ctx, 1); /* the clock needs 0.1 ms, and the maker waits after some others */
	}
	d->fast = true;
	return gn_display_ok(d);
}

/* Section 6-1-2-3 wants its slow clock first, and the order. */
void gn_display_sleep(struct gn_display *d)
{
	if (!d->lost) {
		set(d, PWM_CONTROL, 0x00);
		d->fast = false;
		set(d, PLL_INPUT, 7);
		d->host.wait(d->host.ctx, 1);
		set(d, PLL_DIVIDER, 3);
		d->host.wait(d->host.ctx, 1);
		set(d, POWER, 0x00);
		d->host.wait(d->host.ctx, 100);
		set(d, POWER, 0x02);
	}
	d->lost = true;
}

bool gn_display_ok(struct gn_display *d)
{
	/* It is something else after a reset, and if nobody answers. */
	d->lost = d->lost || get(d, PLL_DIVIDER) != PLL_BY_4;
	return !d->lost;
}

static void set_colour(struct gn_display *d, uint8_t number, uint8_t colour)
{
	set(d, number, colour >> 5);
	set(d, (uint8_t)(number + 1), colour >> 2 & 7);
	set(d, (uint8_t)(number + 2), colour & 3);
}

void gn_display_light(struct gn_display *d, bool day, unsigned level)
{
	/* 2, 8, 25, 55 and 100%, which the eye sees as equal steps. */
	static const uint8_t duty[GN_LIGHT_LEVELS] = {4, 20, 63, 140, 255};

	if (d->lost) {
		return;
	}
	if (!d->lit || day != d->day) {
		d->lit = true;
		d->day = day;
		d->x = GN_UI_WIDTH;
		set_colour(d, BACK_COLOUR, gn_ui_palette[day].back);
		set(d, CLEAR, 0x80);
		until_idle(d, MEMORY_BUSY);
	}
	set(d, PWM_DUTY, duty[level < 1 ? 0 : level > GN_LIGHT_LEVELS ? GN_LIGHT_LEVELS - 1 : level - 1]);
	set(d, PWM_CONTROL, 0x8A); /* 60 MHz / 1024 / 256 = 229 Hz */
}

/* Lets the chip work on a rectangle. */
static void start(struct gn_display *d, uint8_t operation, unsigned x, unsigned y, unsigned width, unsigned height)
{
	const unsigned where[6] = {x, y, x, y, width, height};
	for (uint8_t i = 0; i < 12; i++) {
		set(d, (uint8_t)(BTE_SOURCE + i), (uint8_t)(where[i / 2] >> i % 2 * 8));
	}
	set(d, BTE_OPERATION, operation);
	set(d, BTE_CONTROL, 0x80);
}

static void turn_cursor(struct gn_display *d)
{
	start(d, INVERT, d->x * GN_CELL_WIDTH, TOP + d->y * GN_CELL_HEIGHT + CURSOR_TOP, GN_CELL_WIDTH, CURSOR_HEIGHT);
	until_idle(d, BTE_BUSY);
}

/* The dots 1 to 8 of a cell; 0 and 9 are always empty. */
static uint8_t dots(uint8_t cell, unsigned row)
{
	unsigned i = cell >= 0xA1 ? cell - 0xA1u + 94 : cell - 0x21u;
	if (cell < 0x21 || (cell > 0x7E && cell < 0xA1)) {
		return 0;
	}
	uint32_t n = gn_font_index[i] & (((uint32_t)2 << row) - 1);
	if (!n) {
		return 0;
	}
	/* How many bits are set. */
	n -= n >> 1 & 0x55555555;
	n = (n & 0x33333333) + (n >> 2 & 0x33333333);
	n = ((n + (n >> 4)) & 0x0F0F0F0F) * 0x01010101u >> 24;
	return gn_font_rows[(gn_font_index[i] >> GN_CELL_HEIGHT) + n - 1];
}

void gn_display_draw(struct gn_display *d, unsigned x, unsigned y, enum gn_look look, const uint8_t *cells, size_t len)
{
	const struct gn_palette *p = &gn_ui_palette[d->day];
	bool inverse = look == GN_LOOK_INVERSE;

	if (d->lost || y >= GN_UI_HEIGHT || x >= GN_UI_WIDTH || !len || len > GN_UI_WIDTH - x) {
		return;
	}
	set_colour(d, BACK_COLOUR, inverse ? p->ink[0] : p->back);
	set_colour(d, BACK_COLOUR + 3, inverse ? p->back : p->ink[look]);
	start(d, EXPAND, x * GN_CELL_WIDTH, TOP + y * GN_CELL_HEIGHT, (unsigned)len * GN_CELL_WIDTH, GN_CELL_HEIGHT);
	select(d, MEMORY);
	d->line[0] = WRITE_DATA;
	for (unsigned row = 0; row < GN_CELL_HEIGHT; row++) {
		size_t n = 1;
		uint32_t bits = 0;
		unsigned have = 0;
		for (size_t i = 0; i < len; i++) {
			bits = bits << GN_CELL_WIDTH | (uint32_t)dots(cells[i], row) << 1;
			for (have += GN_CELL_WIDTH; have >= 8; have -= 8) {
				d->line[n++] = (uint8_t)(bits >> (have - 8));
			}
		}
		if (have) {
			d->line[n++] = (uint8_t)(bits << (8 - have));
		}
		until_idle(d, MEMORY_BUSY);
		if (d->lost) {
			return;
		}
		d->host.write(d->host.ctx, true, d->line, n);
	}
	until_idle(d, BTE_BUSY);
	if (d->y == y && d->x >= x && d->x < x + len) {
		turn_cursor(d);
	}
}

void gn_display_cursor(struct gn_display *d, unsigned x, unsigned y)
{
	if (d->lost || (x == d->x && (y == d->y || x == GN_UI_WIDTH))) {
		return;
	}
	if (d->x < GN_UI_WIDTH) {
		turn_cursor(d);
	}
	d->x = GN_UI_WIDTH;
	if (x < GN_UI_WIDTH && y < GN_UI_HEIGHT) {
		d->x = (uint8_t)x;
		d->y = (uint8_t)y;
		turn_cursor(d);
	}
}

void gn_display_say(struct gn_display *d, unsigned row, const char *text)
{
	const unsigned y = row * 32;

	set_colour(d, BACK_COLOUR, gn_ui_palette[0].back);
	set_colour(d, BACK_COLOUR + 3, gn_ui_palette[0].ink[0]);
	set(d, FONT_SIZE, 0x05);
	set(d, FONT_X, 16);
	set(d, FONT_X + 1, 0);
	set(d, FONT_X + 2, (uint8_t)y);
	set(d, FONT_X + 3, (uint8_t)(y >> 8));
	set(d, MODE, 0x80);
	for (unsigned i = 0; i < 48 && !d->lost; i++) {
		set(d, MEMORY, (uint8_t)(*text ? *text++ : ' '));
		until_idle(d, MEMORY_BUSY);
	}
	set(d, MODE, 0);
}
