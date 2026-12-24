/* SPDX-License-Identifier: GPL-3.0-only */
/* The address book: 96 names, in one file of 32 bytes for each, /lfs/contacts. */
#ifndef GRIDNET_CONTACTS_H
#define GRIDNET_CONTACTS_H

#include "../files/fs.h"
#include "../protocol/packet.h"

#define GN_CONTACTS 96
#define GN_NAME_MAX 27 /* bytes of UTF-8 */

struct gn_contacts {
	struct gn_fs fs;
	uint8_t count;
	uint8_t order[GN_CONTACTS]; /* places in the file, by name */
	struct {
		struct gn_addr addr; /* 0.0.0.0: free */
		uint8_t key[4]; /* the first letters, for sorting */
	} at[GN_CONTACTS];
};

/* False if the file system does not work. */
bool gn_contacts_load(struct gn_contacts *c, const struct gn_fs *fs);
/* The name for an address: its length, or 0 if it has none. */
size_t gn_contacts_name(const struct gn_contacts *c, struct gn_addr addr, uint8_t name[GN_NAME_MAX]);
/* By name: number `index` of `count`. */
struct gn_addr gn_contacts_get(const struct gn_contacts *c, unsigned index);
/* The first whose name begins like that; `count` if there is none. */
unsigned gn_contacts_find(const struct gn_contacts *c, const uint8_t *text, size_t len);
/* Add one or give it another name. False if there are 96, or it cannot be stored. */
bool gn_contacts_set(struct gn_contacts *c, struct gn_addr addr, const uint8_t *name, size_t len);
bool gn_contacts_remove(struct gn_contacts *c, struct gn_addr addr);

#endif
