/* SPDX-License-Identifier: GPL-3.0-only */
/* Random packets for the router, under the sanitizers, with its invariants
 * checked along the way. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "router.h"

enum { F_NEIGHBOUR = 0x01, F_ROUTE = 0x02, F_SAY = 0x40 }; /* as in router.c */

static uint32_t state = 1;
static unsigned sent;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

static const struct gn_router *router;

static void on_send(void *ctx, enum gn_interface iface, enum gn_type type, const uint8_t *payload, size_t len)
{
	(void)ctx;
	assert(iface < GN_INTERFACES && !router->iface[iface].is_down);
	if (type == GN_ROUTE) {
		assert(len > 0 && len <= GN_SIGNED_PAYLOAD_MAX && len % GN_ROUTE_ENTRY_SIZE == 0);
		for (size_t at = 0; at < len; at += GN_ROUTE_ENTRY_SIZE) {
			assert(payload[at + 4] >= 1 && payload[at + 4] <= GN_COST_INFINITY);
		}
	} else {
		assert(type == GN_BEACON && len == 0);
	}
	sent++;
}

static uint32_t on_random(void *ctx, uint32_t max)
{
	(void)ctx;
	return rnd(max + 1);
}

static bool on_acquaintance(void *ctx, struct gn_addr addr)
{
	(void)ctx;
	return addr.b[3] % 3 == 0;
}

static bool on_may_refuse(void *ctx)
{
	(void)ctx;
	return rnd(2);
}

static void on_new_route(void *ctx, struct gn_addr addr)
{
	(void)ctx;
	(void)addr;
}

static void check(const struct gn_router *r)
{
	size_t routes = 0;

	for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
		const struct gn_destination *d = &r->dest[n];
		int through = 0;

		for (int i = 0; i < GN_INTERFACES; i++) {
			assert(!(d->on[i].flags & F_SAY));
			assert(!r->iface[i].is_down || (!d->on[i].flags && !d->on[i].advertised));
			if (d->on[i].flags & F_ROUTE) {
				through++;
				assert(r->dest[d->route_via].on[i].flags & F_NEIGHBOUR);
			}
		}
		assert(through == (d->route_cost != 0));
		if (d->route_cost) {
			assert(d->route_cost < GN_COST_INFINITY);
			routes++;
		}
	}
	assert(routes <= GN_MAX_ROUTES);
}

static struct gn_addr some_address(uint32_t range)
{
	const uint32_t n = rnd(range);

	return (struct gn_addr){{1, 1, (uint8_t)(n >> 8), (uint8_t)n}};
}

int main(void)
{
	const struct gn_router_callbacks cb = {NULL, on_send, on_random, on_acquaintance, on_may_refuse, on_new_route};
	struct gn_router *r = malloc(sizeof(*r));

	assert(r);
	router = r;
	for (int round = 0; round < 40; round++) {
		const uint32_t range = round % 2 ? 40 : 1500;
		int64_t now = round % 3 ? rnd(1000000) : INT64_C(1) << 33; /* four months */

		gn_router_init(r, some_address(range), &cb, now);
		gn_router_attach(r, GN_PLC, 4, now);
		if (round % 4) {
			gn_router_attach(r, GN_MESH, 1, now);
			gn_router_attach(r, GN_LINK, 1, now);
		}
		for (int step = 0; step < 5000; step++) {
			const enum gn_interface iface = round % 4 ? (enum gn_interface)rnd(GN_INTERFACES) : GN_PLC;
			const uint8_t len = (uint8_t)rnd(GN_SIGNED_PAYLOAD_MAX + 1);
			uint8_t *payload = malloc(len ? len : 1);
			struct gn_packet pkt = {.src = some_address(range / 4), .relayed = rnd(9) == 0};
			struct gn_path path;

			assert(payload);
			for (size_t i = 0; i < len; i++) {
				payload[i] = (uint8_t)rnd(256);
			}
			for (size_t at = 0; at + 5 <= len; at += 5) {
				memcpy(payload + at, some_address(range).b, 4);
				payload[at + 4] = (uint8_t)(rnd(8) ? rnd(66) : rnd(256));
			}
			pkt.payload = payload;
			pkt.payload_len = len;

			gn_router_run(r, now);
			assert(gn_router_next(r) > now);
			gn_router_overheard(r, &pkt, iface, now);
			if (rnd(3)) {
				gn_router_received(r, &pkt, iface, now);
			}
			if (rnd(2)) {
				gn_router_route(r, &pkt, iface, now);
			}
			const struct gn_addr addr = some_address(range);
			if (rnd(4) == 0) {
				gn_router_query(r, addr, now);
				gn_router_refuse(r, addr, iface, now);
			}
			if (gn_router_path(r, addr, now, &path) && rnd(3) == 0) {
				gn_router_distrust(r, addr, &path, now - rnd(5000), now);
			}
			if (rnd(100) == 0) {
				gn_router_switch(r, (enum gn_interface)rnd(GN_INTERFACES), rnd(3), now);
			}
			if (rnd(100) == 0) {
				gn_router_leave(r, (enum gn_interface)rnd(GN_INTERFACES), now);
			}
			if (rnd(50) == 0) {
				gn_router_digest(r, iface, now);
			}
			check(r);
			free(payload);
			now += rnd(20) ? rnd(3000) : rnd(1500000);
		}
	}
	assert(sent > 10000);
	free(r);
	puts("stress_router: ok");
	return 0;
}
