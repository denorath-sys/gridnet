/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The Terminal's cell, its cable and the button that switches it on and off. The hardware
 * switches it on, and keeps it on by itself; switching off is ours.
 */
#ifndef GRIDNET_POWER_H
#define GRIDNET_POWER_H

#include <stdbool.h>
#include <stdint.h>

struct gn_power_host {
	void *ctx;
	/* Of the cell, in millivolts. */
	unsigned (*battery)(void *ctx);
	/* Is there one that gives 5 volts? */
	bool (*cable)(void *ctx);
	/* Is the button held down? */
	bool (*button)(void *ctx);
	/* Everything loses its power, but not before the button is let go. */
	void (*off)(void *ctx);
};

#define GN_POWER_UNKNOWN 0xFF /* there is no cell, as far as one can see */

enum gn_power_end {
	GN_POWER_ON,
	GN_POWER_TOUCHED, /* it still is, but the button was pressed for a moment */
	GN_POWER_BUTTON, /* it was held down for long enough */
	GN_POWER_EMPTY,	 /* the cell is */
};

/* All private to power.c, but for what is marked. */
struct gn_power {
	uint8_t percent; /* to be read; in steps of 5 */
	bool cable;	 /* to be read */
	bool armed;	 /* the button has been up since the start */
	bool down;	 /* the button was, last time */
	int64_t down_at, look_at, empty_at;
	uint32_t level; /* 8 times the millivolts, smoothed */
};

void gn_power_init(struct gn_power *p, const struct gn_power_host *host, int64_t now);
/* At least every 100 ms. `changed`: whether `percent` or `cable` have. */
enum gn_power_end gn_power_run(struct gn_power *p, const struct gn_power_host *host, int64_t now, bool *changed);

#endif
