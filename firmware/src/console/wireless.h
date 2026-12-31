/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The Bluetooth keyboard of a Terminal, as far as it needs no Bluetooth: how far pairing has got,
 * and its keys. The rest is in firmware/radio/main/keys_ble.c. Plain C99, no RTOS, no allocation.
 */
#ifndef GRIDNET_WIRELESS_H
#define GRIDNET_WIRELESS_H

#include "../keyboard/hid.h"
#include "found.h"
#include "wire.h"

struct gn_wireless_host {
	void *ctx;
	/* Look for keyboards that want to be paired: gn_wireless_found(). */
	void (*seek)(void *ctx);
	/* Pair with this one, instead of the one we have: gn_wireless_step(), gn_wireless_here(). */
	void (*choose)(void *ctx, const uint8_t id[GN_FOUND_ID]);
	/* No more of that. The one we have, if any, may come back. */
	void (*stop)(void *ctx);
	void (*forget)(void *ctx);
	/* For the main processor: see GN_KEY. */
	gn_hid_key *key;
	/* What GN_KEYS_STATE tells is not what it was. */
	void (*changed)(void *ctx);
};

/* Private to wireless.c. */
struct gn_wireless {
	struct gn_wireless_host host;
	bool paired, here;
	uint8_t step; /* GN_KEYS_NONE while nobody is pairing */
	int64_t until;
	uint32_t code;
	struct gn_found_list found;
	struct gn_hid hid;
};

void gn_wireless_init(struct gn_wireless *w, const struct gn_wireless_host *host);
void gn_wireless_run(struct gn_wireless *w, int64_t now);
int64_t gn_wireless_next(const struct gn_wireless *w);

/* What the user wants. */
void gn_wireless_seek(struct gn_wireless *w, int64_t now);
bool gn_wireless_choose(struct gn_wireless *w, const uint8_t id[GN_FOUND_ID], int64_t now);
void gn_wireless_stop(struct gn_wireless *w);
void gn_wireless_forget(struct gn_wireless *w);
enum gn_keys_step gn_wireless_state(const struct gn_wireless *w);

/* What Bluetooth says. */
void gn_wireless_found(struct gn_wireless *w, const uint8_t id[GN_FOUND_ID], int8_t strength);
void gn_wireless_code(struct gn_wireless *w, uint32_t code);
/* GN_KEYS_NONE or GN_KEYS_AWAY: whether we have one; it is not connected. Or why pairing has failed. */
void gn_wireless_step(struct gn_wireless *w, enum gn_keys_step step);
void gn_wireless_here(struct gn_wireless *w, const struct gn_hid_map *map);
void gn_wireless_report(struct gn_wireless *w, uint8_t report, const uint8_t *data, size_t len, int64_t now);

#endif
