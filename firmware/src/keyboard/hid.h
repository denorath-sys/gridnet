/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * A keyboard that is not ours: what it says about its reports, in the language of USB (Device
 * Class Definition for HID 1.11, 6.2.2), and what the reports then mean, with the letters of a
 * Turkish Q keyboard (docs/keyboard.md). Plain C99, no RTOS, no allocation.
 */
#ifndef GRIDNET_HID_H
#define GRIDNET_HID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GN_HID_FIELDS 8

/* Where the keys are in the reports. */
struct gn_hid_map {
	uint8_t count;
	struct gn_hid_field {
		uint8_t report; /* its number, 0 if there is only one */
		bool list;      /* of keys that are down; otherwise a bit for each key */
		uint8_t size;   /* bits, of each */
		uint8_t count;
		uint16_t at;    /* bits from the beginning */
		int16_t first;  /* the key for 0, or for the first bit */
	} field[GN_HID_FIELDS];
};

/* False if there are no keys in it. */
bool gn_hid_read(struct gn_hid_map *map, const uint8_t *text, size_t len);

struct gn_hid {
	struct gn_hid_map map;
	uint8_t down[GN_HID_FIELDS][32]; /* a bit for each key, by field */
	bool capitals;
	uint8_t last; /* the key that repeats */
	uint32_t repeats;
	int64_t repeat_at;
};

/* A character, or one of enum gn_key. `repeated`: the key is still down. */
typedef void gn_hid_key(void *ctx, uint32_t key, bool repeated);

/* Also when the keyboard has gone: then nothing is down any more. */
void gn_hid_init(struct gn_hid *h, const struct gn_hid_map *map);
/* Without the number that USB puts in front. */
void gn_hid_report(struct gn_hid *h, uint8_t report, const uint8_t *data, size_t len, int64_t now, gn_hid_key *key, void *ctx);
void gn_hid_run(struct gn_hid *h, int64_t now, gn_hid_key *key, void *ctx);
int64_t gn_hid_next(const struct gn_hid *h);

#endif
