/* SPDX-License-Identifier: GPL-3.0-only */
#include "found.h"

#include <string.h>

bool gn_found_add(struct gn_found_list *list, const uint8_t id[GN_FOUND_ID], bool owned, int8_t strength)
{
	struct gn_found *const f = list->at;
	size_t at = 0;

	while (at < list->count && memcmp(f[at].id, id, GN_FOUND_ID) != 0) {
		at++;
	}
	if (at < list->count) {
		if (f[at].strength == strength && f[at].owned == owned) {
			return false;
		}
	} else if (at < GN_MAX_FOUND) {
		list->count++;
	} else if (f[--at].strength >= strength) {
		return false;
	}
	/* `at` is free now. Move what is weaker down, or what is stronger up. */
	for (; at > 0 && f[at - 1].strength < strength; at--) {
		f[at] = f[at - 1];
	}
	for (; at + 1u < list->count && f[at + 1].strength > strength; at++) {
		f[at] = f[at + 1];
	}
	memcpy(f[at].id, id, GN_FOUND_ID);
	f[at].owned = owned;
	f[at].strength = strength;
	return true;
}
