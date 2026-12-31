/* SPDX-License-Identifier: GPL-3.0-only */
/* What the radio has found and the user is to choose from: Adapters or keyboards, strongest first. */
#ifndef GRIDNET_FOUND_H
#define GRIDNET_FOUND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GN_MAX_FOUND 8
#define GN_FOUND_ID 8

struct gn_found {
	uint8_t id[GN_FOUND_ID];
	bool owned;
	int8_t strength; /* dBm */
};

struct gn_found_list {
	uint8_t count;
	struct gn_found at[GN_MAX_FOUND];
};

/* False if that changes nothing. */
bool gn_found_add(struct gn_found_list *list, const uint8_t id[GN_FOUND_ID], bool owned, int8_t strength);

#endif
