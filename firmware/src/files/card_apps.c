/* SPDX-License-Identifier: GPL-3.0-only */
#include "card_apps.h"

#include <string.h>

enum { NONE = UINT32_MAX };

bool gn_card_apps_begin(struct gn_card_apps *a)
{
	enum gn_card_result result;
	uint32_t size;

	a->known[0] = 0;
	a->there = false;
	if (!gn_card_begin(&a->card, &a->host)) {
		return false;
	}
	result = gn_card_find(&a->card, 0, "APPS       ", GN_CARD_DIRECTORY, &size);
	a->there = result == GN_CARD_FOUND;
	a->directory = a->card.first;
	/* 0 would be the first one again. */
	return result != GN_CARD_ERROR && (!a->there || a->directory);
}

/* "/SD:/apps/SHOP.FTH" is "SHOP    FTH" there. */
static void short_name(char name[GN_CARD_NAME], const char *path)
{
	size_t n = 0;

	memset(name, ' ', GN_CARD_NAME);
	for (path += sizeof(GN_CARD_APPS); *path; path++) {
		if (*path == '.') {
			n = 8;
		} else if (n < GN_CARD_NAME) {
			name[n++] = *path;
		}
	}
}

int32_t gn_card_apps_size(struct gn_card_apps *a, const char *path)
{
	char name[GN_CARD_NAME];
	enum gn_card_result result;

	short_name(name, path);
	if (!memcmp(name, a->known, sizeof(name))) {
		return (int32_t)a->size;
	}
	if (!a->there) {
		return -1;
	}
	a->known[0] = 0;
	result = gn_card_find(&a->card, a->directory, name, 0, &a->size);
	if (result != GN_CARD_FOUND) {
		return result == GN_CARD_END ? -1 : -2;
	}
	if (a->size > INT32_MAX) {
		return -2;
	}
	memcpy(a->known, name, sizeof(name));
	a->sector = NONE;
	return (int32_t)a->size;
}

bool gn_card_apps_read(struct gn_card_apps *a, const char *path, uint32_t at, uint8_t *data, size_t len)
{
	const int32_t size = gn_card_apps_size(a, path);

	if (size < 0 || at > (uint32_t)size || len > (uint32_t)size - at) {
		return false;
	}
	for (; len; len--, at++) {
		if (a->sector != at / GN_SECTOR) {
			a->sector = NONE;
			if (!gn_card_read(&a->card, at / GN_SECTOR, a->data)) {
				return false;
			}
			a->sector = at / GN_SECTOR;
		}
		*data++ = a->data[at % GN_SECTOR];
	}
	return true;
}

struct listing {
	void (*each)(void *to, const char *name);
	void *to;
};

static bool one(void *to, const uint8_t *entry)
{
	const struct listing *l = to;
	char name[GN_CARD_NAME + 2];
	size_t n = 0;

	if (entry[0] == 0xE5 || entry[11] & (GN_CARD_LABEL | GN_CARD_DIRECTORY)) {
		return false;
	}
	for (size_t i = 0; i < GN_CARD_NAME; i++) {
		if (i == 8) {
			name[n++] = '.';
		}
		if (entry[i] != ' ') {
			name[n++] = (char)entry[i];
		}
	}
	name[n] = 0;
	l->each(l->to, name);
	return false;
}

bool gn_card_apps_list(struct gn_card_apps *a, void (*each)(void *to, const char *name), void *to)
{
	struct listing l = {each, to};

	return !a->there || gn_card_walk(&a->card, a->directory, one, &l) == GN_CARD_END;
}
