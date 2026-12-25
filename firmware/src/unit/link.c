/* SPDX-License-Identifier: GPL-3.0-only */
#include "link.h"

#include <string.h>

#include "monocypher.h"

/* ms */
#define SEARCH 10000   /* between two scans */
#define SCAN_TIME 5000 /* then the driver has forgotten it */
#define JOIN_TIME 10000
#define HELLO 5000
#define SILENCE 17000 /* three without an answer */
#define SHUN 60000
#define SHUN_DYING 8000 /* longer than its capacitor lasts, and less than SEARCH */
#define BELIEVE_UP 3000
#define BELIEVE_DOWN 8000
#define NOT_CHANGING INT64_MAX /* see `changing` */

const uint8_t gn_hello[GN_HELLO_SIZE] = {'H', 1};
const uint8_t gn_farewell[GN_HELLO_SIZE] = {'H', 2};

static bool same(struct gn_addr a, struct gn_addr b)
{
	return !memcmp(a.b, b.b, GN_ADDR_SIZE);
}

/* ------------------------------ the Terminal ------------------------------ */

static void idle(struct gn_tether *t, int64_t until)
{
	t->state = GN_TETHER_IDLE;
	t->answered = false;
	t->at = until;
}

/* Not this one until then: it does not let us in, or is not what it seems. */
static void shun(struct gn_tether *t, int64_t until)
{
	size_t place = 0;

	for (size_t i = 0; i < GN_MAX_LINKS; i++) {
		if (same(t->shunned[i].address, t->tried)) {
			place = i;
			break;
		}
		if (t->shunned[i].until < t->shunned[place].until) {
			place = i;
		}
	}
	t->shunned[place].address = t->tried;
	t->shunned[place].until = until;
	t->preferred = false;
}

static bool is_shunned(const struct gn_tether *t, struct gn_addr address, int64_t now)
{
	for (size_t i = 0; i < GN_MAX_LINKS; i++) {
		if (same(t->shunned[i].address, address) && now < t->shunned[i].until) {
			return true;
		}
	}
	return false;
}

void gn_tether_init(struct gn_tether *t, const struct gn_link_host *host, int64_t now)
{
	memset(t, 0, sizeof(*t));
	t->host = *host;
	t->changing = NOT_CHANGING;
	for (size_t i = 0; i < GN_MAX_LINKS; i++) {
		t->shunned[i].until = INT64_MIN;
	}
	idle(t, now);
}

static void step(struct gn_tether *t, int64_t now)
{
	if (now < t->at) {
		return;
	}
	switch (t->state) {
	case GN_TETHER_IDLE:
		t->count = t->host.links(t->host.ctx, t->links);
		memset(t->strength, 0, sizeof(t->strength));
		if (t->count) {
			t->state = GN_TETHER_SCANNING;
			t->at = now + SCAN_TIME;
			t->host.scan(t->host.ctx);
		} else {
			t->at = INT64_MAX; /* until gn_tether_paired() */
		}
		break;
	case GN_TETHER_SCANNING:
		idle(t, now + SEARCH);
		break;
	case GN_TETHER_JOINING:
		shun(t, now + SHUN);
		idle(t, now);
		t->host.leave(t->host.ctx);
		break;
	case GN_TETHER_JOINED:
		if (now - t->heard >= SILENCE) {
			shun(t, now + SHUN);
			idle(t, now);
			t->host.leave(t->host.ctx);
			break;
		}
		if (now >= t->hello_at) {
			t->hello_at = now + HELLO;
			t->host.send(t->host.ctx, gn_hello, GN_HELLO_SIZE);
		}
		t->at = t->hello_at < t->heard + SILENCE ? t->hello_at : t->heard + SILENCE;
		break;
	}
}

void gn_tether_run(struct gn_tether *t, int64_t now)
{
	step(t, now);
	if (t->up == t->answered) {
		t->changing = NOT_CHANGING;
	} else if (t->changing == NOT_CHANGING) {
		t->changing = now;
	}
	if (t->changing != NOT_CHANGING && now - t->changing >= (t->up ? BELIEVE_DOWN : BELIEVE_UP)) {
		t->up = !t->up;
		t->changing = NOT_CHANGING;
	}
}

int64_t gn_tether_next(const struct gn_tether *t)
{
	int64_t at = t->at;

	if (t->up == t->answered) {
		return at;
	}
	if (t->changing == NOT_CHANGING) {
		return INT64_MIN;
	}
	if (t->changing + (t->up ? BELIEVE_DOWN : BELIEVE_UP) < at) {
		at = t->changing + (t->up ? BELIEVE_DOWN : BELIEVE_UP);
	}
	return at;
}

void gn_tether_found(struct gn_tether *t, const char *name, int8_t strength)
{
	char ours[17], passphrase[33];

	if (t->state != GN_TETHER_SCANNING) {
		return;
	}
	for (size_t i = 0; i < t->count; i++) {
		gn_pairing_wifi(&t->links[i], ours, passphrase);
		if (!strcmp(name, ours) && (!t->strength[i] || strength > t->strength[i])) {
			t->strength[i] = strength < 0 ? strength : -1;
		}
	}
	crypto_wipe(passphrase, sizeof(passphrase));
}

void gn_tether_scanned(struct gn_tether *t, int64_t now)
{
	char name[17], passphrase[33];
	size_t best = GN_MAX_LINKS;

	if (t->state != GN_TETHER_SCANNING) {
		return;
	}
	for (size_t i = 0; i < t->count; i++) {
		if (!t->strength[i] || is_shunned(t, t->links[i].address, now)) {
			continue;
		}
		if (t->preferred && same(t->links[i].address, t->prefer)) {
			best = i;
			break;
		}
		if (best == GN_MAX_LINKS || t->strength[i] > t->strength[best]) {
			best = i;
		}
	}
	if (best == GN_MAX_LINKS) {
		idle(t, now + SEARCH);
		return;
	}
	t->tried = t->links[best].address;
	t->state = GN_TETHER_JOINING;
	t->at = now + JOIN_TIME;
	gn_pairing_wifi(&t->links[best], name, passphrase);
	t->host.join(t->host.ctx, name, passphrase);
	crypto_wipe(passphrase, sizeof(passphrase));
}

void gn_tether_joined(struct gn_tether *t, int64_t now)
{
	if (t->state != GN_TETHER_JOINING) {
		return;
	}
	t->state = GN_TETHER_JOINED;
	t->preferred = false;
	t->answered = false;
	t->at = t->hello_at = t->heard = now;
}

void gn_tether_lost(struct gn_tether *t, int64_t now)
{
	if (t->state == GN_TETHER_JOINING) {
		shun(t, now + SHUN);
		idle(t, now);
	} else if (t->state == GN_TETHER_JOINED) {
		idle(t, now);
	}
}

void gn_tether_heard(struct gn_tether *t, int64_t now)
{
	if (t->state == GN_TETHER_JOINED) {
		t->answered = true;
		t->heard = now;
	}
}

void gn_tether_farewell(struct gn_tether *t, int64_t now)
{
	if (t->state != GN_TETHER_JOINED) {
		return;
	}
	t->up = false;
	t->changing = NOT_CHANGING;
	shun(t, now + SHUN_DYING);
	idle(t, now);
	t->host.leave(t->host.ctx);
}

void gn_tether_paired(struct gn_tether *t, struct gn_addr adapter, int64_t now)
{
	const bool was_there = t->state == GN_TETHER_JOINING || t->state == GN_TETHER_JOINED;

	for (size_t i = 0; i < GN_MAX_LINKS; i++) {
		if (same(t->shunned[i].address, adapter)) {
			t->shunned[i].until = INT64_MIN;
		}
	}
	t->prefer = adapter;
	t->preferred = true;
	/* Its Wi-Fi has to start first. */
	idle(t, now + 1000);
	if (was_there) {
		t->host.leave(t->host.ctx);
	}
}

/* ------------------------------- the Adapter ------------------------------ */

void gn_stations_heard(struct gn_stations *s, const uint8_t mac[GN_MAC_SIZE], int64_t now)
{
	size_t place = 0;

	for (size_t i = 0; i < s->count; i++) {
		if (!memcmp(s->station[i].mac, mac, GN_MAC_SIZE)) {
			s->station[i].heard = now;
			return;
		}
		if (s->station[i].heard < s->station[place].heard) {
			place = i;
		}
	}
	if (s->count < GN_MAX_STATIONS) {
		place = s->count++;
	}
	memcpy(s->station[place].mac, mac, GN_MAC_SIZE);
	s->station[place].heard = now;
}

int64_t gn_stations_run(struct gn_stations *s, int64_t now)
{
	int64_t next = INT64_MAX;

	for (size_t i = 0; i < s->count;) {
		if (now - s->station[i].heard >= SILENCE) {
			s->station[i] = s->station[--s->count];
			continue;
		}
		if (s->station[i].heard + SILENCE < next) {
			next = s->station[i].heard + SILENCE;
		}
		i++;
	}
	return next;
}
