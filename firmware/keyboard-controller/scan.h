/* SPDX-License-Identifier: GPL-3.0-only */
/* From the contacts of the keyboard to what the GD32VF103 is told (docs/keyboard.md).
 * Plain C99, nothing about the chip. */
#ifndef GRIDNET_SCAN_H
#define GRIDNET_SCAN_H

#include <stdbool.h>
#include <stdint.h>

#define GN_SCAN_STEADY 5   /* ms without a bounce until a change counts */
#define GN_SCAN_REPEAT 100 /* ms between two reports of a key that is down */

/* All private to scan.c. */
struct gn_scan {
	uint8_t down[8];              /* a bit for each key: row by row, bit 0 for column 0 */
	uint8_t count[3][8];          /* for how many ms each has been different, a bit of it in each array */
	uint8_t again[8];             /* still to be reported again */
	uint8_t queue[128];           /* changes: the first byte of each report */
	uint8_t head, tail, ms, half; /* `half` of a report has been sent, or 0 */
};

void gn_scan_init(struct gn_scan *s);
/* Every ms, with the contacts that are closed. */
void gn_scan_tick(struct gn_scan *s, const uint8_t closed[8]);
/* The next byte to send, or -1. */
int gn_scan_next(struct gn_scan *s);
/* No key is down or about to be, and everything has been sent. */
bool gn_scan_is_idle(const struct gn_scan *s);

#endif
