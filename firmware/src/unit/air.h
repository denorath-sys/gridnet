/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Packets on their way to the Wi-Fi radio, or the powerline modem: what waits for its turn, and how a packet looks
 * there. Plain C99.
 *
 * An ESP-NOW frame holds 250 bytes, and a packet can have 251. So it goes without its CRC-16:
 * Wi-Fi has a CRC-32 of its own for each frame. The link between Terminal and Adapter does the
 * same. On the powerline all of a packet goes out.
 */
#ifndef GRIDNET_AIR_H
#define GRIDNET_AIR_H

#include "../node/node.h"
#include "rhythm.h"

#define GN_AIR_MAX (GN_PACKET_MAX - GN_CRC_SIZE) /* 249 */
#define GN_AIR_WAITING 24

/* `out` has room for GN_PACKET_MAX. Returns the packet's size, or 0 if that is none. */
size_t gn_air_unwrap(const uint8_t *frame, size_t len, uint8_t *out);

/* One radio, which sends one frame after the other. */
struct gn_air {
	bool sending;
	int64_t since;
	uint8_t from, count;
	uint32_t dropped; /* there was no room */
	struct {
		struct gn_claim claim;
		bool urgent;
		uint8_t len;
		uint8_t data[GN_AIR_MAX];
	} waiting[GN_AIR_WAITING];
};

/* `packet` is whole. False if there is no room. */
bool gn_air_add(struct gn_air *a, const uint8_t *packet, size_t len, struct gn_claim claim);
/* The next frame to be sent, if the radio is free: valid until the next call. Then call
 * gn_air_sent() when it is out. NULL if there is none. */
const uint8_t *gn_air_next(struct gn_air *a, const struct gn_node *node, enum gn_interface iface, int64_t now,
			   size_t *len);
void gn_air_sent(struct gn_air *a);
/* The radio has got another frame, which was not in here. */
void gn_air_taken(struct gn_air *a, int64_t now);
/* Or, instead of these two: the next frame that is still wanted, which stays the next one until
 * gn_air_drop(). */
const uint8_t *gn_air_peek(struct gn_air *a, const struct gn_node *node, enum gn_interface iface, int64_t now,
			   size_t *len);
void gn_air_drop(struct gn_air *a);
/* Is there a message among them, or are they many? */
enum gn_demand gn_air_demand(const struct gn_air *a);
void gn_air_clear(struct gn_air *a);
/* When to call gn_air_next() again although nothing has happened: a driver that never says that
 * a frame is out must not silence us for good. */
int64_t gn_air_due(const struct gn_air *a);

#endif
