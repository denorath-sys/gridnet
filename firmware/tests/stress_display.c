/* SPDX-License-Identifier: GPL-3.0-only */
/* The display's driver on a stand-in for the RA8875: random drawing, compared dot by dot,
 * and a display that restarts, hangs or is not there, at any moment. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "ra8875.h"

static uint32_t state = 1;
static struct gn_display d;
static struct {
	uint8_t cell[GN_UI_HEIGHT][GN_UI_WIDTH], look[GN_UI_HEIGHT][GN_UI_WIDTH];
	unsigned x, y, level;
	bool day;
} want;

static uint32_t rnd(uint32_t n)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % n;
}

static void clear(void)
{
	memset(want.cell, ' ', sizeof(want.cell));
	memset(want.look, 0, sizeof(want.look));
	want.x = GN_UI_WIDTH;
}

static void begin(void)
{
	assert(gn_display_init(&d, &panel_host) && gn_display_ok(&d));
	assert(panel_brightness() == 0); /* what is in its memory is not shown */
	want.day = rnd(2);
	want.level = 1 + rnd(5);
	gn_display_light(&d, want.day, want.level);
	clear();
}

static void compare(void)
{
	for (unsigned y = 0; y < 480; y++) {
		for (unsigned x = 0; x < 800; x++) {
			const unsigned column = x / 10, row = (y - 2) / 19;
			const bool inside = y >= 2 && row < GN_UI_HEIGHT;

			assert(panel.dot[y][x] == panel_expects(&gn_ui_palette[want.day], inside ? want.cell[row][column] : ' ',
				inside ? want.look[row][column] : 0, x % 10, (y - 2) % 19, inside && want.x == column && want.y == row));
		}
	}
	assert(panel_brightness() == want.level);
}

static void act(void)
{
	uint8_t cells[GN_UI_WIDTH];
	unsigned x = rnd(GN_UI_WIDTH), y = rnd(GN_UI_HEIGHT), len = rnd(4) ? 1 + rnd(GN_UI_WIDTH - x) : 1;
	const unsigned look = rnd(4);

	if (want.x < GN_UI_WIDTH - 3 && !rnd(3)) { /* close to the cursor */
		x = want.x > 3 ? want.x - rnd(4) : want.x;
		y = want.y;
		len = 1 + rnd(4);
	}
	switch (rnd(12)) {
	case 0:
		want.level = 1 + rnd(5);
		if (!rnd(3)) {
			want.day = !want.day;
			clear();
		}
		gn_display_light(&d, want.day, want.level);
		break;
	case 1:
	case 2:
	case 3:
		want.x = rnd(5) ? x : GN_UI_WIDTH;
		want.y = y;
		gn_display_cursor(&d, want.x, want.y);
		break;
	case 4: /* nonsense does nothing */
		gn_display_draw(&d, x, GN_UI_HEIGHT + rnd(9), look, cells, len);
		gn_display_draw(&d, GN_UI_WIDTH + rnd(9), y, look, cells, 1);
		gn_display_draw(&d, x, y, look, cells, GN_UI_WIDTH - x + 1 + rnd(9));
		gn_display_draw(&d, x, y, look, cells, 0);
		break;
	default:
		for (unsigned i = 0; i < len; i++) {
			cells[i] = want.cell[y][x + i] = (uint8_t)rnd(256);
			want.look[y][x + i] = (uint8_t)look;
		}
		gn_display_draw(&d, x, y, look, cells, len);
	}
}

static void faults(void)
{
	for (unsigned i = 0; i < 400; i++) {
		begin();
		for (unsigned k = rnd(5); k; k--) {
			act();
		}
		const unsigned long before = panel.reads;
		panel.fault = (enum panel_fault)(1 + rnd(4));
		if (panel.fault == PANEL_RESTARTED) {
			panel_restart();
		}
		for (unsigned k = 0; k < 50; k++) {
			act();
		}
		/* It does not wait for it again and again. */
		assert(panel.reads - before < 25000);
		/* One that hangs is only noticed when it has been waited for. */
		assert(!gn_display_ok(&d));
		if (panel.fault == PANEL_GONE || panel.fault == PANEL_DEAD) {
			assert(!gn_display_init(&d, &panel_host));
			act();
		}
		panel.fault = PANEL_WELL;
		begin();
		act();
		compare();
	}
}

int main(int argc, char **argv)
{
	uint8_t row[GN_UI_WIDTH];

	if (argc > 1) {
		state = (uint32_t)atoi(argv[1]);
	}
	begin();
	compare();
	for (unsigned i = 0; i < 20000; i++) {
		act();
		if (i % 40 == 0) {
			compare();
		}
	}
	faults();

	begin();
	memset(row, 'x', sizeof(row));
	panel.bytes = panel.transfers = panel.reads = 0;
	for (unsigned y = 0; y < GN_UI_HEIGHT; y++) {
		gn_display_draw(&d, 0, y, GN_LOOK_NORMAL, row, sizeof(row));
	}
	printf("stress_display: ok; a full screen takes %lu bytes in %lu transfers, and %lu questions\n", panel.bytes,
	       panel.transfers, panel.reads);
	return 0;
}
