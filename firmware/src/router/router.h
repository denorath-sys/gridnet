/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Who can be reached, and by which way. The rules and the reasons for them are
 * in docs/routing.md (R1-R7, and the digest of R9); the reference is
 * tools/protocol-sim, and firmware/tests holds this to it.
 *
 * Plain C99, no RTOS, no allocation. One struct gn_router holds everything, and
 * one task owns it: nothing here locks. Time is passed in, in milliseconds
 * since boot.
 *
 *     gn_router_init(&r, address, &callbacks);
 *     gn_router_attach(&r, GN_PLC, 4, now);
 *     for (;;) {
 *             wait for a packet, at most until gn_router_next(&r);
 *             gn_router_run(&r, now);
 *             ...
 *     }
 *
 * gn_router_run() must be called when it is due. Ages are kept in 16 bits, and
 * after more than an hour without a call they would be misread.
 *
 * What this takes from others are packets whose signature has been checked and
 * that are not replays, except where a function says otherwise.
 */
#ifndef GRIDNET_ROUTER_H
#define GRIDNET_ROUTER_H

#include "../protocol/packet.h"

/* The last is between a Terminal and its own Adapter (docs/channels.md C5). */
enum gn_interface { GN_PLC, GN_MESH, GN_LINK, GN_INTERFACES };

#define GN_COST_INFINITY 64
#define GN_ROUTE_ENTRY_SIZE 5 /* 4-byte address, 1-byte cost */
#define GN_MAX_ROUTE_ENTRIES (GN_SIGNED_PAYLOAD_MAX / GN_ROUTE_ENTRY_SIZE)

/* Bounds on the tables (docs/threat-model.md). */
#define GN_MAX_DESTINATIONS 256 /* at most 256: `via` is one byte */
#define GN_MAX_ROUTES 192
#define GN_MAX_STRANGE_ROUTES 96
#define GN_MAX_STRANGE_NEIGHBOURS 64 /* per interface */
#define GN_MAX_ASKED 16

struct gn_router_callbacks {
	void *ctx;
	/* Sign and transmit a GN_ROUTE or GN_BEACON to everyone on `iface`. The
	 * payload is only valid during the call. */
	void (*send)(void *ctx, enum gn_interface iface, enum gn_type type, const uint8_t *payload, size_t len);
	/* A random number from 0 to `max`, both included. */
	uint32_t (*random)(void *ctx, uint32_t max);
	/* Have we known this address for long enough not to call it a stranger? */
	bool (*is_acquaintance)(void *ctx, struct gn_addr addr);
	/* Is there airtime left for telling someone that we have no route? */
	bool (*may_refuse)(void *ctx);
	/* There is a route to `addr` now, and there was none before. */
	void (*new_route)(void *ctx, struct gn_addr addr);
};

/* The rest of this file down to the functions is private to router.c. */

/* What we know about one address on one interface. Times are in ticks of 100 ms,
 * modulo 2^16, and mean something only if the flag beside them is set. */
struct gn_link {
	uint16_t heard;     /* NEIGHBOUR: last signed packet */
	uint16_t overheard; /* NEIGHBOUR: last packet, signed or not */
	uint16_t withdrawn; /* WITHDRAWN: repeat the poison until */
	uint16_t wanted;    /* WANTED: advertise although it is audible, until */
	uint8_t advertised; /* cost we last told this interface, 0 if none */
	uint8_t flags;
};

struct gn_destination {
	struct gn_addr addr;
	uint16_t route_seen;
	uint8_t route_cost; /* 0 if there is no route */
	uint8_t route_via;  /* index of the neighbour it goes through */
	struct gn_link on[GN_INTERFACES];
};

struct gn_asked {
	struct gn_addr addr;
	uint16_t at;
	bool used;
};

struct gn_router_interface {
	int64_t last_transmit;
	int64_t last_triggered;
	int64_t beacon_at;
	int64_t sync_at;
	int64_t flush_at;    /* GN_NEVER if none is scheduled, as below */
	int64_t announce_at;
	uint8_t hop_cost;    /* 0 if not attached */
	bool is_down;
};

struct gn_router {
	struct gn_addr address;
	struct gn_router_callbacks cb;
	int64_t sweep_at;
	struct gn_router_interface iface[GN_INTERFACES];
	struct gn_asked queries[GN_MAX_ASKED];
	struct gn_asked refusals[GN_MAX_ASKED];
	struct gn_destination dest[GN_MAX_DESTINATIONS];
};

#define GN_NEVER INT64_MAX

struct gn_path {
	uint8_t cost;
	struct gn_addr next_hop;
	enum gn_interface iface;
};

void gn_router_init(struct gn_router *r, struct gn_addr address, const struct gn_router_callbacks *cb, int64_t now);
void gn_router_attach(struct gn_router *r, enum gn_interface iface, uint8_t hop_cost, int64_t now);

/* The link is gone, or back. Nobody is heard on one that is gone, and nothing is
 * said there. It is up after attaching. */
void gn_router_switch(struct gn_router *r, enum gn_interface iface, bool up, int64_t now);
/* The same, but we do it ourselves, and tell those who are there first (R11). */
void gn_router_leave(struct gn_router *r, enum gn_interface iface, int64_t now);

/* Do what is due, and when to come back at the latest. The latter changes with
 * every call to the functions below. */
void gn_router_run(struct gn_router *r, int64_t now);
int64_t gn_router_next(const struct gn_router *r);

/* The cheapest known way to `addr`; false if there is none. */
bool gn_router_path(const struct gn_router *r, struct gn_addr addr, int64_t now, struct gn_path *path);

/* How many are in earshot on `iface`, at most 255. */
uint8_t gn_router_neighbours(const struct gn_router *r, enum gn_interface iface, int64_t now);

/* R9: CRC-32 of the sorted addresses in earshot on `iface`, ours included. */
struct gn_addr gn_router_digest(const struct gn_router *r, enum gn_interface iface, int64_t now);

/* We put a signed packet of our own on `iface`. What went through the `send`
 * callback is already accounted for. */
void gn_router_transmitted(struct gn_router *r, enum gn_interface iface, int64_t now);

/* Any well-formed packet arrived, believed or not. */
void gn_router_overheard(struct gn_router *r, const struct gn_packet *pkt, enum gn_interface iface, int64_t now);

/* A signed packet arrived. For a ROUTE, call gn_router_route() next. */
void gn_router_received(struct gn_router *r, const struct gn_packet *pkt, enum gn_interface iface, int64_t now);
void gn_router_route(struct gn_router *r, const struct gn_packet *pkt, enum gn_interface iface, int64_t now);

/* We have something for `addr` and no way to it: ask. */
void gn_router_query(struct gn_router *r, struct gn_addr addr, int64_t now);

/* Someone on `iface` relied on us for a way to `addr` that we do not have. */
void gn_router_refuse(struct gn_router *r, struct gn_addr addr, enum gn_interface iface, int64_t now);

/* What we sent to `addr` along `path` at time `since` got no answer, and a
 * flood then did. */
void gn_router_distrust(struct gn_router *r, struct gn_addr addr, const struct gn_path *path, int64_t since,
			int64_t now);

#endif
