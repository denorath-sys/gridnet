/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The Terminal's display (hardware/bom.md): 800 by 480 dots behind an RA8875 on SPI.
 * It shows 80 by 25 cells of 10 by 19 dots, in two colours each. Plain C99, no RTOS,
 * no allocation.
 *
 * The letters are our own (font.h), as the chip's are smaller and lack six of the
 * Turkish ones. The chip gets one bit for a dot and makes the colours itself.
 *
 *     gn_display_init(&d, &host);       takes some 80 ms; false if there is no display
 *     gn_display_sleep();               dark, and takes 0.3 mA; gn_display_init() wakes it up
 *     gn_display_light(), gn_display_draw(), gn_display_cursor() for struct gn_ui_host
 *     now and then:
 *     if (!gn_display_ok(&d) && gn_display_init(&d, &host)) { gn_ui_redraw(&ui); }
 */
#ifndef GRIDNET_DISPLAY_H
#define GRIDNET_DISPLAY_H

#include "../ui/ui.h"

#define GN_CELL_WIDTH 10
#define GN_CELL_HEIGHT 19

struct gn_display_host {
	void *ctx;
	void (*reset)(void *ctx, bool active);
	void (*wait)(void *ctx, unsigned ms);
	/* With the display selected all the time, SPI mode 3. The clock is 6.6 MHz at most, or
	 * if `fast`, 20 MHz for writing and 10 MHz for reading. */
	void (*write)(void *ctx, bool fast, const uint8_t *data, size_t len);
	/* Sends `first`, and returns the byte that comes after it. Always fast. */
	uint8_t (*read)(void *ctx, uint8_t first);
};

/* All private to display.c. */
struct gn_display {
	struct gn_display_host host;
	bool fast, lost, lit, day;
	uint8_t x, y; /* the cursor; x is GN_UI_WIDTH if there is none */
	uint8_t line[1 + GN_UI_WIDTH * GN_CELL_WIDTH / 8];
};

bool gn_display_init(struct gn_display *d, const struct gn_display_host *host);
/* It forgets everything and nothing is sent to it any more, whatever is drawn. Takes 100 ms. */
void gn_display_sleep(struct gn_display *d);
/* False if it has forgotten its settings, or no longer answers. */
bool gn_display_ok(struct gn_display *d);
/* Clears the display the first time, and when `day` changes. */
void gn_display_light(struct gn_display *d, bool day, unsigned level);
void gn_display_draw(struct gn_display *d, unsigned x, unsigned y, enum gn_look look, const uint8_t *cells, size_t len);
/* A bar at the bottom of the cell. None if x is GN_UI_WIDTH. */
void gn_display_cursor(struct gn_display *d, unsigned x, unsigned y);
/* For the bootloader, which has no room for our font: with the display's own, twice as
 * large. Row 0 to 14, 48 characters, the rest is filled up with spaces. */
void gn_display_say(struct gn_display *d, unsigned row, const char *text);

#endif
