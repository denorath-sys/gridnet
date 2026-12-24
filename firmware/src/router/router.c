/* SPDX-License-Identifier: GPL-3.0-only */
#include "router.h"

#include <string.h>

#define SECONDS(s) ((int64_t)(s) * 1000)
#define JITTER(ms) ((ms) / 10) /* added to every periodic interval, at random */
/* Three announcements in a row have to go missing. */
#define STALE_AFTER(ms) (3 * ((ms) + JITTER(ms)) + SECONDS(10))

#define BEACON_INTERVAL SECONDS(300)
#define BOOT_BEACON_WINDOW SECONDS(30)
#define SYNC_INTERVAL SECONDS(600)
#define SWEEP_INTERVAL SECONDS(60)
#define TRIGGER_DELAY_MIN SECONDS(1)
#define TRIGGER_DELAY_MAX SECONDS(5)
#define TRIGGER_MIN_INTERVAL SECONDS(30)

#define TICK 100
#define TICKS(ms) ((uint16_t)((ms) / TICK))
#define NEIGHBOUR_STALE TICKS(STALE_AFTER(BEACON_INTERVAL))
#define ROUTE_STALE TICKS(STALE_AFTER(SYNC_INTERVAL))
#define WANTED_LIFETIME ROUTE_STALE
/* Past the next sync, however late, but not the one after. */
#define WITHDRAWN_LIFETIME TICKS(SYNC_INTERVAL + JITTER(SYNC_INTERVAL) + TICK)
#define QUERY_INTERVAL TICKS(SECONDS(600))
#define REFUSAL_INTERVAL TICKS(TRIGGER_MIN_INTERVAL)

enum {
	NEIGHBOUR = 0x01, /* directly audible, as of the last sweep */
	ROUTE = 0x02,     /* the route goes through this interface */
	PENDING = 0x04,   /* changed since we last advertised */
	ANSWER = 0x08,    /* owed to someone who asked, changed or not */
	WITHDRAWN = 0x10,
	WANTED = 0x20,
	SAY = 0x40,       /* goes into the advertisement being written */
};

typedef char gn_via_fits_one_byte[GN_MAX_DESTINATIONS <= 256 ? 1 : -1];

/* ------------------------------ small things ------------------------------ */

static uint16_t ticks(int64_t ms)
{
	return (uint16_t)(ms / TICK);
}

static uint16_t age(uint16_t then, int64_t now)
{
	return (uint16_t)(ticks(now) - then);
}

/* Is the deadline still ahead? */
static bool ahead(uint16_t deadline, int64_t now)
{
	const uint16_t left = (uint16_t)(deadline - ticks(now));

	return left != 0 && left < 0x8000;
}

static bool same(struct gn_addr a, struct gn_addr b)
{
	return memcmp(a.b, b.b, GN_ADDR_SIZE) == 0;
}

static bool before(struct gn_addr a, struct gn_addr b)
{
	return memcmp(a.b, b.b, GN_ADDR_SIZE) < 0;
}

static int64_t jittered(struct gn_router *r, int64_t interval)
{
	return interval + r->cb.random(r->cb.ctx, (uint32_t)JITTER(interval));
}

static bool is_up(const struct gn_router *r, int i)
{
	return r->iface[i].hop_cost != 0 && !r->iface[i].is_down;
}

static void say(struct gn_router *r, int i, enum gn_type type, const uint8_t *payload, size_t len, int64_t now)
{
	r->iface[i].last_transmit = now;
	r->cb.send(r->cb.ctx, (enum gn_interface)i, type, payload, len);
}

static void say_unreachable(struct gn_router *r, int i, struct gn_addr addr, int64_t now)
{
	uint8_t entry[GN_ROUTE_ENTRY_SIZE];

	memcpy(entry, addr.b, GN_ADDR_SIZE);
	entry[GN_ADDR_SIZE] = GN_COST_INFINITY;
	say(r, i, GN_ROUTE, entry, sizeof(entry), now);
}

/* ------------------------------- the table -------------------------------- */

/* The flags it has on any interface. */
static uint8_t flags(const struct gn_destination *d)
{
	uint8_t all = 0;

	for (int i = 0; i < GN_INTERFACES; i++) {
		all |= d->on[i].flags;
	}
	return all;
}

static bool live(const struct gn_destination *d)
{
	return d->route_cost != 0 || (flags(d) & NEIGHBOUR);
}

static bool in_use(const struct gn_destination *d)
{
	for (int i = 0; i < GN_INTERFACES; i++) {
		if (d->on[i].flags || d->on[i].advertised) {
			return true;
		}
	}
	return d->route_cost != 0;
}

static struct gn_destination *find(const struct gn_router *r, struct gn_addr addr)
{
	for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
		if (same(r->dest[n].addr, addr) && in_use(&r->dest[n])) {
			return (struct gn_destination *)&r->dest[n];
		}
	}
	return NULL;
}

/* Ticks until there is no more reason to remember a lost destination. */
static int32_t time_left(const struct gn_destination *d, int64_t now)
{
	int32_t most = INT32_MIN;

	for (int i = 0; i < GN_INTERFACES; i++) {
		const struct gn_link *on = &d->on[i];
		const int32_t withdrawn = (int16_t)(uint16_t)(on->withdrawn - ticks(now));
		const int32_t wanted = (int16_t)(uint16_t)(on->wanted - ticks(now));

		if ((on->flags & WITHDRAWN) && withdrawn > most) {
			most = withdrawn;
		}
		if ((on->flags & WANTED) && wanted > most) {
			most = wanted;
		}
	}
	return most;
}

/* The record for `addr`, a new one if need be. When all are taken, the lost
 * destination that would be forgotten soonest makes room, unless its loss has
 * yet to be advertised. */
static struct gn_destination *find_or_add(struct gn_router *r, struct gn_addr addr, int64_t now)
{
	struct gn_destination *slot = find(r, addr);

	if (slot) {
		return slot;
	}
	for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
		struct gn_destination *d = &r->dest[n];

		if (!in_use(d)) {
			slot = d;
			break;
		}
		if (live(d) || (flags(d) & PENDING)) {
			continue;
		}
		if (!slot || time_left(d, now) < time_left(slot, now) ||
		    (time_left(d, now) == time_left(slot, now) && before(d->addr, slot->addr))) {
			slot = d;
		}
	}
	if (slot) {
		memset(slot, 0, sizeof(*slot));
		slot->addr = addr;
	}
	return slot;
}

static bool audible(const struct gn_destination *d, int i, int64_t now)
{
	return d && (d->on[i].flags & NEIGHBOUR) && age(d->on[i].heard, now) <= NEIGHBOUR_STALE;
}

static bool is_acquaintance(const struct gn_router *r, struct gn_addr addr)
{
	return r->cb.is_acquaintance(r->cb.ctx, addr);
}

static bool room_for_neighbour(const struct gn_router *r, struct gn_addr addr, int i)
{
	size_t strangers = 0;

	if (is_acquaintance(r, addr)) {
		return true;
	}
	for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
		strangers += (r->dest[n].on[i].flags & NEIGHBOUR) && !is_acquaintance(r, r->dest[n].addr);
	}
	return strangers < GN_MAX_STRANGE_NEIGHBOURS;
}

static bool room_for_route(const struct gn_router *r, const struct gn_destination *via)
{
	size_t routes = 0;
	size_t strange = 0;

	for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
		if (r->dest[n].route_cost) {
			routes++;
			strange += !is_acquaintance(r, r->dest[r->dest[n].route_via].addr);
		}
	}
	return routes < GN_MAX_ROUTES && (strange < GN_MAX_STRANGE_ROUTES || is_acquaintance(r, via->addr));
}

/* The cost we would advertise for `d` on interface `i`, or 0 to stay silent.
 *
 * Silent if it is audible on that interface, because whoever hears us most
 * likely hears it too (R3), unless someone there has said otherwise (R7).
 * Silent if we only know it through that interface (R5, split horizon). */
static uint8_t offer(const struct gn_router *r, const struct gn_destination *d, int i, int64_t now)
{
	uint8_t best = 0;

	for (int o = 0; o < GN_INTERFACES; o++) {
		if (o != i && audible(d, o, now) && (!best || r->iface[o].hop_cost < best)) {
			best = r->iface[o].hop_cost;
		}
	}
	if (d->route_cost && !(d->on[i].flags & ROUTE) && (!best || d->route_cost < best)) {
		best = d->route_cost;
	}
	if (audible(d, i, now)) {
		if (!(d->on[i].flags & WANTED) || !ahead(d->on[i].wanted, now)) {
			return 0;
		}
		if (!best || r->iface[i].hop_cost < best) {
			best = r->iface[i].hop_cost;
		}
	}
	return best;
}

/* -------------------------------- changes --------------------------------- */

static void schedule_flush(struct gn_router *r, int i, int64_t now)
{
	struct gn_router_interface *iface = &r->iface[i];
	const uint32_t window = (uint32_t)(TRIGGER_DELAY_MAX - TRIGGER_DELAY_MIN);

	if (iface->flush_at != GN_NEVER) {
		return;
	}
	iface->flush_at = now + TRIGGER_DELAY_MIN + r->cb.random(r->cb.ctx, window);
	if (iface->flush_at < iface->last_triggered + TRIGGER_MIN_INTERVAL) {
		iface->flush_at = iface->last_triggered + TRIGGER_MIN_INTERVAL;
	}
}

static void changed(struct gn_router *r, struct gn_destination *d, int64_t now)
{
	for (int i = 0; i < GN_INTERFACES; i++) {
		if (is_up(r, i)) {
			d->on[i].flags |= PENDING;
			schedule_flush(r, i, now);
		}
	}
}

static bool routed(const struct gn_router *r, const struct gn_destination *d, const struct gn_destination *via, int i)
{
	return d->route_cost && (d->on[i].flags & ROUTE) && &r->dest[d->route_via] == via;
}

static void clear_route(struct gn_destination *d)
{
	d->route_cost = 0;
	for (int i = 0; i < GN_INTERFACES; i++) {
		d->on[i].flags &= (uint8_t)~ROUTE;
	}
}

static void unlearn(struct gn_router *r, struct gn_destination *d, const struct gn_destination *via, int i,
		    int64_t now)
{
	if (routed(r, d, via, i)) {
		clear_route(d);
		changed(r, d, now);
	}
}

/* And everything routed through it: `route_via` never names a record that is
 * not a neighbour on the route's interface. */
static void forget_neighbour(struct gn_router *r, struct gn_destination *d, int i, int64_t now)
{
	d->on[i].flags &= (uint8_t)~NEIGHBOUR;
	for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
		unlearn(r, &r->dest[n], d, i, now);
	}
	changed(r, d, now);
}

/* ------------------------------- listening -------------------------------- */

void gn_router_transmitted(struct gn_router *r, enum gn_interface iface, int64_t now)
{
	r->iface[iface].last_transmit = now;
}

void gn_router_overheard(struct gn_router *r, const struct gn_packet *pkt, enum gn_interface iface, int64_t now)
{
	struct gn_destination *d = pkt->relayed ? NULL : find(r, pkt->src);

	if (d) {
		d->on[iface].overheard = ticks(now);
	}
}

void gn_router_received(struct gn_router *r, const struct gn_packet *pkt, enum gn_interface iface, int64_t now)
{
	struct gn_destination *d;

	/* A relayed packet names its originator, not whoever transmitted it. */
	if (pkt->relayed || !is_up(r, iface)) {
		return;
	}
	d = find(r, pkt->src);
	const bool is_new = !audible(d, iface, now);
	if (is_new) {
		if (!room_for_neighbour(r, pkt->src, iface)) {
			return;
		}
		d = find_or_add(r, pkt->src, now);
		if (!d) {
			return;
		}
	}
	d->on[iface].flags |= NEIGHBOUR;
	d->on[iface].heard = d->on[iface].overheard = ticks(now);
	if (is_new) {
		if (d->route_cost >= r->iface[iface].hop_cost) {
			clear_route(d);
		}
		changed(r, d, now);
	}
}

static void learn(struct gn_router *r, struct gn_addr addr, uint8_t cost, const struct gn_destination *via, int i,
		  int64_t now)
{
	struct gn_destination *d = find(r, addr);
	const bool ours = d && routed(r, d, via, i);
	const uint8_t old_cost = d ? d->route_cost : 0;

	for (int o = 0; o < GN_INTERFACES; o++) {
		if (audible(d, o, now) && r->iface[o].hop_cost <= cost) {
			unlearn(r, d, via, i, now);
			return;
		}
	}
	if (old_cost && !ours && cost >= old_cost) {
		return;
	}
	if (!old_cost) {
		if (!room_for_route(r, via)) {
			return;
		}
		d = find_or_add(r, addr, now);
		if (!d) {
			return;
		}
	}
	clear_route(d);
	d->route_cost = cost;
	d->route_via = (uint8_t)(via - r->dest);
	d->route_seen = ticks(now);
	d->on[i].flags |= ROUTE;
	if (!ours || old_cost != cost) {
		changed(r, d, now);
	}
	if (!old_cost) {
		r->cb.new_route(r->cb.ctx, addr);
	}
}

/* Someone on `i` just offered `d`. If we were about to answer the same question
 * no better, do not. */
static void stand_down(const struct gn_router *r, struct gn_destination *d, uint8_t cost, int i, int64_t now)
{
	if ((d->on[i].flags & ANSWER) && cost <= offer(r, d, i, now)) {
		d->on[i].flags &= (uint8_t)~ANSWER;
		if (!d->on[i].advertised) {
			d->on[i].flags &= (uint8_t)~WANTED;
		}
	}
}

static void answer(struct gn_router *r, struct gn_destination *d, int i, int64_t now)
{
	if (audible(d, i, now)) {
		d->on[i].flags |= WANTED;
		d->on[i].wanted = (uint16_t)(ticks(now) + WANTED_LIFETIME);
	}
	if (offer(r, d, i, now)) {
		d->on[i].flags |= ANSWER;
		schedule_flush(r, i, now);
	}
}

void gn_router_route(struct gn_router *r, const struct gn_packet *pkt, enum gn_interface iface, int64_t now)
{
	struct gn_router_interface *in = &r->iface[iface];
	struct gn_destination *via = find(r, pkt->src);

	if (!audible(via, iface, now)) {
		return; /* there was no room for this neighbour, so none for what it knows */
	}
	for (size_t at = 0; at + GN_ROUTE_ENTRY_SIZE <= pkt->payload_len; at += GN_ROUTE_ENTRY_SIZE) {
		const uint8_t cost = pkt->payload[at + GN_ADDR_SIZE];
		struct gn_destination *d;
		struct gn_addr addr;

		memcpy(addr.b, pkt->payload + at, GN_ADDR_SIZE);
		if (same(addr, r->address)) {
			/* Somebody asks for us. */
			if (cost >= GN_COST_INFINITY && now - in->last_transmit >= TRIGGER_MIN_INTERVAL &&
			    in->announce_at == GN_NEVER) {
				in->announce_at = now + r->cb.random(r->cb.ctx, (uint32_t)TRIGGER_DELAY_MIN);
			}
			continue;
		}
		d = find(r, addr);
		if (d == via && cost >= GN_COST_INFINITY) { /* it says goodbye (R11) */
			forget_neighbour(r, d, iface, now);
			return;
		}
		if (d) {
			stand_down(r, d, cost, iface, now);
		}
		if (cost + in->hop_cost < GN_COST_INFINITY) {
			learn(r, addr, (uint8_t)(cost + in->hop_cost), via, iface, now);
		} else if (d) {
			unlearn(r, d, via, iface, now);
			if (cost >= GN_COST_INFINITY) {
				answer(r, d, iface, now);
			}
		}
	}
}

/* --------------------------------- asking --------------------------------- */

/* False if we did this for `addr` less than `interval` ago. */
static bool long_enough_ago(const struct gn_asked *asked, struct gn_addr addr, uint16_t interval, int64_t now)
{
	for (size_t n = 0; n < GN_MAX_ASKED; n++) {
		if (asked[n].used && same(asked[n].addr, addr)) {
			return age(asked[n].at, now) >= interval;
		}
	}
	return true;
}

static void note(struct gn_asked *asked, struct gn_addr addr, int64_t now)
{
	struct gn_asked *slot = NULL;

	for (size_t n = 0; n < GN_MAX_ASKED; n++) {
		if (asked[n].used && same(asked[n].addr, addr)) {
			slot = &asked[n];
			break;
		}
		/* Otherwise a free one, or else the oldest. */
		if (!slot || (slot->used && (!asked[n].used || age(asked[n].at, now) > age(slot->at, now) ||
					     (asked[n].at == slot->at && before(asked[n].addr, slot->addr))))) {
			slot = &asked[n];
		}
	}
	slot->used = true;
	slot->addr = addr;
	slot->at = ticks(now);
}

void gn_router_query(struct gn_router *r, struct gn_addr addr, int64_t now)
{
	if (!long_enough_ago(r->queries, addr, QUERY_INTERVAL, now)) {
		return;
	}
	note(r->queries, addr, now);
	for (int i = 0; i < GN_INTERFACES; i++) {
		if (is_up(r, i)) {
			say_unreachable(r, i, addr, now);
		}
	}
}

void gn_router_refuse(struct gn_router *r, struct gn_addr addr, enum gn_interface iface, int64_t now)
{
	if (!is_up(r, iface) || !long_enough_ago(r->refusals, addr, REFUSAL_INTERVAL, now) || !r->cb.may_refuse(r->cb.ctx)) {
		return;
	}
	note(r->refusals, addr, now);
	say_unreachable(r, iface, addr, now);
}

void gn_router_distrust(struct gn_router *r, struct gn_addr addr, const struct gn_path *path, int64_t since,
			int64_t now)
{
	struct gn_destination *hop = find(r, path->next_hop);

	if (!hop || !(hop->on[path->iface].flags & NEIGHBOUR)) {
		return; /* already forgotten, with every route through it */
	}
	if (age(hop->on[path->iface].overheard, now) < age(ticks(since), now)) {
		return; /* still there; the packet was just lost */
	}
	if (same(path->next_hop, addr)) {
		forget_neighbour(r, hop, path->iface, now);
	} else {
		struct gn_destination *d = find(r, addr);

		if (d) {
			unlearn(r, d, hop, path->iface, now);
		}
	}
}

/* -------------------------------- talking --------------------------------- */

/* Decide what to tell interface `i` about `d`, and remember having told it. An
 * unchanged cost is only repeated if `force`; a lost destination is poisoned
 * (R5). */
static void consider(struct gn_router *r, struct gn_destination *d, int i, bool force, int64_t now)
{
	struct gn_link *on = &d->on[i];
	const uint8_t cost = offer(r, d, i, now);

	if (cost) {
		if (force || cost != on->advertised) {
			on->flags |= SAY;
		}
		on->advertised = cost;
		on->flags &= (uint8_t)~WITHDRAWN;
	} else if (on->advertised) {
		on->advertised = 0;
		if (!audible(d, i, now)) {
			on->flags |= SAY | WITHDRAWN;
			on->withdrawn = (uint16_t)(ticks(now) + WITHDRAWN_LIFETIME);
		}
	}
}

/* Send everything marked SAY, cheapest first, in as many packets as it takes.
 * Returns whether there was anything. */
static bool advertise(struct gn_router *r, int i, int64_t now)
{
	uint8_t payload[GN_MAX_ROUTE_ENTRIES * GN_ROUTE_ENTRY_SIZE];
	size_t len = 0;
	bool any = false;

	for (;;) {
		struct gn_destination *next = NULL;
		uint8_t next_cost = 0;

		/* Sorting in place would invalidate every `route_via`. */
		for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
			struct gn_destination *d = &r->dest[n];
			const uint8_t cost = d->on[i].advertised ? d->on[i].advertised : GN_COST_INFINITY;

			if ((d->on[i].flags & SAY) &&
			    (!next || cost < next_cost || (cost == next_cost && before(d->addr, next->addr)))) {
				next = d;
				next_cost = cost;
			}
		}
		if (next) {
			next->on[i].flags &= (uint8_t)~SAY;
			memcpy(payload + len, next->addr.b, GN_ADDR_SIZE);
			payload[len + GN_ADDR_SIZE] = next_cost;
			len += GN_ROUTE_ENTRY_SIZE;
			any = true;
		}
		if (len == sizeof(payload) || (!next && len)) {
			say(r, i, GN_ROUTE, payload, len, now);
			len = 0;
		}
		if (!next) {
			return any;
		}
	}
}

/* Triggered update (R4): only what changed for this interface. */
static void flush(struct gn_router *r, int i, int64_t now)
{
	r->iface[i].flush_at = GN_NEVER;
	if (!is_up(r, i)) {
		return;
	}
	for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
		struct gn_link *on = &r->dest[n].on[i];

		if (on->flags & (PENDING | ANSWER)) {
			consider(r, &r->dest[n], i, on->flags & ANSWER, now);
			on->flags &= (uint8_t)~(PENDING | ANSWER);
		}
	}
	if (advertise(r, i, now)) {
		r->iface[i].last_triggered = now;
	}
}

/* The full table (R4), for whoever missed a triggered update. */
static void sync(struct gn_router *r, int i, int64_t now)
{
	r->iface[i].sync_at = now + jittered(r, SYNC_INTERVAL);
	if (!is_up(r, i)) {
		return;
	}
	for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
		struct gn_destination *d = &r->dest[n];
		struct gn_link *on = &d->on[i];

		consider(r, d, i, true, now);
		if (on->flags & WITHDRAWN) {
			if (ahead(on->withdrawn, now)) {
				on->flags |= SAY;
			} else {
				on->flags &= (uint8_t)~WITHDRAWN;
			}
		}
		on->flags &= (uint8_t)~PENDING;
	}
	advertise(r, i, now);
}

/* R2: only a node that has said nothing of its own for a whole interval has to
 * announce itself. */
static void beacon(struct gn_router *r, int i, int64_t now)
{
	if (is_up(r, i) && now - r->iface[i].last_transmit >= BEACON_INTERVAL) {
		say(r, i, GN_BEACON, NULL, 0, now);
	}
	r->iface[i].beacon_at = (is_up(r, i) ? r->iface[i].last_transmit : now) + jittered(r, BEACON_INTERVAL);
}

static void expire(struct gn_asked *asked, uint16_t interval, int64_t now)
{
	for (size_t n = 0; n < GN_MAX_ASKED; n++) {
		asked[n].used = asked[n].used && age(asked[n].at, now) < interval;
	}
}

/* Forget neighbours gone quiet, everything routed through them, and routes
 * nobody has refreshed. */
static void sweep(struct gn_router *r, int64_t now)
{
	for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
		struct gn_destination *d = &r->dest[n];

		for (int i = 0; i < GN_INTERFACES; i++) {
			if ((d->on[i].flags & NEIGHBOUR) && !audible(d, i, now)) {
				forget_neighbour(r, d, i, now);
			}
			if ((d->on[i].flags & WANTED) && !ahead(d->on[i].wanted, now)) {
				d->on[i].flags &= (uint8_t)~WANTED;
			}
		}
		if (d->route_cost && age(d->route_seen, now) > ROUTE_STALE) {
			clear_route(d);
			changed(r, d, now);
		}
	}
	expire(r->queries, QUERY_INTERVAL, now);
	expire(r->refusals, REFUSAL_INTERVAL, now);
	r->sweep_at = now + SWEEP_INTERVAL;
}

/* --------------------------------- timers --------------------------------- */

void gn_router_init(struct gn_router *r, struct gn_addr address, const struct gn_router_callbacks *cb, int64_t now)
{
	memset(r, 0, sizeof(*r));
	r->address = address;
	r->cb = *cb;
	r->sweep_at = now + SWEEP_INTERVAL;
	for (int i = 0; i < GN_INTERFACES; i++) {
		struct gn_router_interface *iface = &r->iface[i];

		iface->beacon_at = iface->sync_at = iface->flush_at = iface->announce_at = GN_NEVER;
		/* Long ago, as far as every interval here is concerned. */
		iface->last_transmit = iface->last_triggered = now - SYNC_INTERVAL;
	}
}

void gn_router_attach(struct gn_router *r, enum gn_interface iface, uint8_t hop_cost, int64_t now)
{
	r->iface[iface].hop_cost = hop_cost;
	r->iface[iface].beacon_at = now + r->cb.random(r->cb.ctx, (uint32_t)BOOT_BEACON_WINDOW);
	/* Staggered over a full interval, so that nodes that boot together do
	 * not sync in lockstep forever after. */
	r->iface[iface].sync_at = now + r->cb.random(r->cb.ctx, (uint32_t)SYNC_INTERVAL);
}

void gn_router_switch(struct gn_router *r, enum gn_interface iface, bool up, int64_t now)
{
	struct gn_router_interface *f = &r->iface[iface];

	if (up != f->is_down) {
		return;
	}
	f->is_down = !up;
	for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
		struct gn_destination *d = &r->dest[n];

		if (up) {
			if (live(d)) {
				d->on[iface].flags |= PENDING;
			}
			continue;
		}
		if (d->on[iface].flags & NEIGHBOUR) {
			forget_neighbour(r, d, iface, now);
		}
		d->on[iface].advertised = 0;
		d->on[iface].flags &= ROUTE; /* until its neighbour's turn */
	}
	if (up) {
		schedule_flush(r, iface, now);
		if (f->announce_at == GN_NEVER) {
			f->announce_at = now + r->cb.random(r->cb.ctx, (uint32_t)TRIGGER_DELAY_MIN);
		}
	}
}

void gn_router_leave(struct gn_router *r, enum gn_interface iface, int64_t now)
{
	if (is_up(r, iface)) {
		say_unreachable(r, iface, r->address, now);
		gn_router_switch(r, iface, false, now);
	}
}

int64_t gn_router_next(const struct gn_router *r)
{
	int64_t next = r->sweep_at;

	for (int i = 0; i < GN_INTERFACES; i++) {
		const struct gn_router_interface *f = &r->iface[i];
		const int64_t due[] = {f->beacon_at, f->sync_at, f->flush_at, f->announce_at};

		for (size_t n = 0; n < sizeof(due) / sizeof(due[0]); n++) {
			next = due[n] < next ? due[n] : next;
		}
	}
	return next;
}

void gn_router_run(struct gn_router *r, int64_t now)
{
	int64_t due;

	while ((due = gn_router_next(r)) <= now) {
		if (due == r->sweep_at) {
			sweep(r, now);
		}
		for (int i = 0; i < GN_INTERFACES; i++) {
			struct gn_router_interface *f = &r->iface[i];

			if (due == f->announce_at) {
				f->announce_at = GN_NEVER;
				if (is_up(r, i)) {
					say(r, i, GN_BEACON, NULL, 0, now);
				}
			}
			if (due == f->beacon_at) {
				beacon(r, i, now);
			}
			if (due == f->flush_at) {
				flush(r, i, now);
			}
			if (due == f->sync_at) {
				sync(r, i, now);
			}
		}
	}
}

/* -------------------------------- questions ------------------------------- */

bool gn_router_path(const struct gn_router *r, struct gn_addr addr, int64_t now, struct gn_path *path)
{
	const struct gn_destination *d = find(r, addr);
	uint8_t best = 0;

	for (int i = 0; d && i < GN_INTERFACES; i++) {
		if (audible(d, i, now) && (!best || r->iface[i].hop_cost < best)) {
			best = r->iface[i].hop_cost;
			*path = (struct gn_path){best, addr, (enum gn_interface)i};
		}
	}
	for (int i = 0; d && i < GN_INTERFACES; i++) {
		if ((d->on[i].flags & ROUTE) && (!best || d->route_cost < best)) {
			best = d->route_cost;
			*path = (struct gn_path){best, r->dest[d->route_via].addr, (enum gn_interface)i};
		}
	}
	return best != 0;
}

static uint32_t crc32_add(uint32_t crc, struct gn_addr addr)
{
	for (size_t n = 0; n < GN_ADDR_SIZE; n++) {
		crc ^= addr.b[n];
		for (int bit = 0; bit < 8; bit++) {
			crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320 : 0);
		}
	}
	return crc;
}

uint8_t gn_router_neighbours(const struct gn_router *r, enum gn_interface iface, int64_t now)
{
	unsigned count = 0;

	for (size_t i = 0; i < GN_MAX_DESTINATIONS; i++) {
		count += audible(&r->dest[i], iface, now);
	}
	return (uint8_t)(count < 255 ? count : 255);
}

struct gn_addr gn_router_digest(const struct gn_router *r, enum gn_interface iface, int64_t now)
{
	const struct gn_addr *last = NULL;
	uint32_t crc = 0xFFFFFFFF;

	for (;;) {
		const struct gn_addr *next = (!last || before(*last, r->address)) ? &r->address : NULL;

		for (size_t n = 0; n < GN_MAX_DESTINATIONS; n++) {
			const struct gn_destination *d = &r->dest[n];

			if (audible(d, iface, now) && (!last || before(*last, d->addr)) &&
			    (!next || before(d->addr, *next))) {
				next = &d->addr;
			}
		}
		if (!next) {
			break;
		}
		crc = crc32_add(crc, *next);
		last = next;
	}
	crc = ~crc;
	return (struct gn_addr){{(uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8), (uint8_t)crc}};
}
