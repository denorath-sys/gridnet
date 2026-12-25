/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The applications on an SD card, for copying them (../ui/apps.h): the three functions of struct
 * gn_fs that it takes, for the files in /SD:/apps. Their names have 8 characters at most, so
 * the short names that every card has are enough: of a longer one the short form has a "~", which
 * no application may have.
 */
#ifndef GRIDNET_CARD_APPS_H
#define GRIDNET_CARD_APPS_H

#include "../boot/card.h"

#define GN_CARD_APPS "/SD:/apps"

/* `host` is set by the caller, the rest is private. */
struct gn_card_apps {
	struct gn_card_host host;
	struct gn_card card;
	bool there; /* the directory */
	uint32_t directory;
	char known[GN_CARD_NAME]; /* the file that `card` reads, or 0 */
	uint32_t size, sector;    /* which sector of it is in `data` */
	uint8_t data[GN_SECTOR];
};

/* False if there is no card, or it cannot be read. Also after another one was put in. */
bool gn_card_apps_begin(struct gn_card_apps *a);
int32_t gn_card_apps_size(struct gn_card_apps *a, const char *path);
bool gn_card_apps_read(struct gn_card_apps *a, const char *path, uint32_t at, uint8_t *data, size_t len);
bool gn_card_apps_list(struct gn_card_apps *a, void (*each)(void *to, const char *name), void *to);

#endif
