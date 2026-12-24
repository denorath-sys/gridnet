/* SPDX-License-Identifier: GPL-3.0-only */
/* What the side with the keys (src/auth) tells the side that acts on packets
 * (src/node), which may be another processor. */
#ifndef GRIDNET_TRUST_H
#define GRIDNET_TRUST_H

#define GN_KEY_SIZE 32
#define GN_TAG_SIZE 16

enum gn_trust {
	GN_TRUST_DROP,          /* not from whom it says, or missing a signature it must have */
	GN_TRUST_UNSIGNED,      /* SRC is whatever the sender typed */
	GN_TRUST_UNKNOWN,       /* signed or sealed, by whom we cannot tell yet */
	GN_TRUST_FIRST_CONTACT, /* the key we just pinned: consistent, nothing more */
	GN_TRUST_PINNED,        /* the key this address has always had */
};

enum gn_freshness {
	GN_NEW,
	GN_DUPLICATE,
	GN_OLD,
	GN_LATER, /* a message too many for now; its sender will try again */
};

#endif
