/* SPDX-License-Identifier: GPL-3.0-only */
/* The whole program of the ESP32-C3, in Terminals and Adapters: a street of four homes. They are
 * paired by what an Adapter's light shows, write to each other through the Adapters, over Wi-Fi
 * and over the powerline, lose the
 * mains and go on without them, and get it back. Then everything goes wrong at once. In the end
 * each message must have arrived once. Wi-Fi is a stand-in; ../radio has the real one. */
#undef NDEBUG
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modem.h"
#include "screen.h"
#include "unit.h"

#define HOMES 4
#define UNITS (2 * HOMES) /* first the Terminals, then the Adapters */
#define SECTORS 28
#define EVENTS 1024
#define NOTES 600

static uint32_t state = 1;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

enum kind { MESH, SENT, LINK, FOUND, SCANNED, JOINED, LOST, TO_RADIO, TO_SCREEN, FROM_MODEM, TO_MODEM, ON_LINE };

struct event {
	int64_t at;
	uint32_t order;
	enum kind kind;
	uint8_t whom, from;
	uint32_t life; /* of the receiver: nothing outlives a reboot */
	int8_t strength;
	uint16_t len;
	uint8_t data[260];
};

struct note {
	uint32_t what, seq;
	uint8_t whom;
	bool told, acknowledged;
};

static struct device {
	struct gn_unit unit;
	uint8_t chip[SECTORS][GN_SECTOR_SIZE];
	unsigned me, home;
	bool powered, must_restart, mains;
	uint32_t life;
	/* Wi-Fi: whose network it is in, and its own */
	int joined;
	char name[17], passphrase[33];
	bool serving, always;
	bool light;
	uint32_t light_changes;
	struct modem modem;
	int64_t begins, ends; /* what it sends on the powerline */
	bool collided;
	/* the main processor */
	struct gn_screen screen;
	struct gn_reply last;
	uint8_t last_bytes[256];
	unsigned replies;
	int64_t pause;
	enum { IDLE, SENDING, ASKING, TELLING, FETCHING, REMOVING } step;
	unsigned open; /* the note it is about */
	uint8_t asked;
	struct note note[NOTES];
	unsigned notes, received_count;
	uint32_t highest;
	uint32_t received[HOMES * NOTES]; /* what */
	struct {
		uint32_t id, seq;
		uint8_t src;
	} seen;
} device[UNITS];

static int64_t now = 1;
static struct event event[EVENTS];
static unsigned events;
static uint32_t order;
static uint32_t loss;	   /* percent, on the mesh */
static bool forgetful;	   /* the Wi-Fi driver sometimes does not answer */
static bool by_hand = true;
static bool apart;	   /* the homes do not hear each other */
static unsigned cuts, frames, link_frames, line_frames, collisions;

static struct event *add(enum kind kind, unsigned whom, int64_t after)
{
	struct event *e = &event[events++];

	assert(events < EVENTS);
	memset(e, 0, sizeof(*e));
	e->at = now + after;
	e->order = order++;
	e->kind = kind;
	e->whom = (uint8_t)whom;
	e->life = device[whom].life;
	return e;
}

/* ---------------------------------- flash --------------------------------- */

static uint32_t cut_in;
static jmp_buf power;

static void maybe_cut(void)
{
	if (cut_in && --cut_in == 0) {
		cuts++;
		longjmp(power, 1);
	}
}

static bool on_read(void *ctx, uint32_t addr, void *data, size_t len)
{
	memcpy(data, &((struct device *)ctx)->chip[0][0] + addr, len);
	return true;
}

static bool on_erase(void *ctx, uint32_t sector)
{
	maybe_cut();
	memset(((struct device *)ctx)->chip[sector], 0xFF, GN_SECTOR_SIZE);
	maybe_cut();
	return true;
}

static bool on_program(void *ctx, uint32_t addr, const void *data, size_t len)
{
	uint8_t *to = &((struct device *)ctx)->chip[0][0] + addr;

	if (cut_in == 1) {
		memcpy(to, data, rnd((uint32_t)len));
	}
	maybe_cut();
	memcpy(to, data, len);
	maybe_cut();
	return true;
}

/* ---------------------------------- Wi-Fi --------------------------------- */

static void on_random(void *ctx, uint8_t *out, size_t len)
{
	(void)ctx;
	while (len--) {
		*out++ = (uint8_t)rnd(256);
	}
}

/* Who hears whom: the same home, or the next. */
static bool in_reach(const struct device *a, const struct device *b)
{
	return a->home == b->home || (!apart && a->home <= b->home + 1 && b->home <= a->home + 1);
}

static void on_mesh_send(void *ctx, const uint8_t *data, size_t len)
{
	struct device *d = ctx;

	frames++;
	assert(len <= 250 && len > 0);
	for (unsigned i = 0; i < UNITS; i++) {
		struct device *to = &device[i];

		if (to != d && to->powered && in_reach(d, to) && rnd(100) >= loss && (i >= HOMES || to->always)) {
			struct event *e = add(MESH, i, 3);

			e->len = (uint8_t)len;
			e->strength = (int8_t)(d->home == to->home ? -40 : -70);
			memcpy(e->data, data, len);
		}
	}
	if (!forgetful || rnd(50)) {
		add(SENT, d->me, 3);
	}
}

static void on_link_send(void *ctx, const uint8_t *mac, const uint8_t *data, size_t len)
{
	struct device *d = ctx;
	const int whom = d->me < HOMES ? d->joined : mac[5];

	link_frames++;
	assert(!mac == (d->me < HOMES));
	/* Only where they are associated. */
	if (whom >= 0 && device[whom].powered && (d->me < HOMES || device[whom].joined == (int)d->me)) {
		struct event *e = add(LINK, (unsigned)whom, 1 + rnd(3));

		e->from = (uint8_t)d->me;
		e->len = (uint8_t)len;
		memcpy(e->data, data, len);
	}
}

static void on_scan(void *ctx)
{
	struct device *d = ctx;

	for (unsigned i = HOMES; i < UNITS; i++) {
		if (device[i].powered && device[i].serving && in_reach(d, &device[i])) {
			struct event *e = add(FOUND, d->me, 60);

			e->strength = (int8_t)(d->home == device[i].home ? -40 : -70);
			strcpy((char *)e->data, device[i].name);
		}
	}
	if (!forgetful || rnd(20)) {
		add(SCANNED, d->me, 60);
	}
}

static void on_join(void *ctx, const char *name, const char *passphrase)
{
	struct device *d = ctx;

	d->joined = -1;
	for (unsigned i = HOMES; i < UNITS; i++) {
		if (device[i].powered && device[i].serving && in_reach(d, &device[i]) && !strcmp(device[i].name, name) &&
		    !strcmp(device[i].passphrase, passphrase)) {
			d->joined = (int)i;
		}
	}
	if (!forgetful || rnd(10)) {
		add(d->joined < 0 ? LOST : JOINED, d->me, 300);
	}
}

static void on_leave(void *ctx)
{
	struct device *d = ctx;

	if (d->joined >= 0) {
		add(LOST, d->me, 5);
	}
	d->joined = -1;
}

/* Whoever was in its network is no longer. */
static void network_ends(struct device *d)
{
	for (unsigned i = 0; i < HOMES; i++) {
		if (device[i].joined == (int)d->me) {
			device[i].joined = -1;
			if (!forgetful || rnd(3)) {
				add(LOST, i, 2000 + rnd(3000)); /* some beacons later */
			}
		}
	}
}

static void on_serve(void *ctx, const char *name, const char *passphrase)
{
	struct device *d = ctx;

	network_ends(d);
	d->serving = true;
	strcpy(d->name, name);
	strcpy(d->passphrase, passphrase);
}

static void on_listen(void *ctx, bool always) { ((struct device *)ctx)->always = always; }
static void on_restart(void *ctx) { ((struct device *)ctx)->must_restart = true; }
static void on_light(void *ctx, bool on)
{
	struct device *d = ctx;

	assert(!d->light_changes || on != d->light);
	d->light = on;
	d->light_changes++;
}

static bool on_mains(void *ctx) { return ((struct device *)ctx)->mains; }

/* -------------------------------- powerline ------------------------------- */

static uint32_t modem_rnd(void *ctx, uint32_t below) { return (void)ctx, rnd(below); }

static void on_modem_reset(void *ctx, bool on) { modem_reset(&((struct device *)ctx)->modem, on, now); }
static void on_modem_request(void *ctx, bool on) { modem_request(&((struct device *)ctx)->modem, on, now); }
static void on_modem_write(void *ctx, const uint8_t *data, size_t len, bool command)
{
	struct device *d = ctx;
	struct event *e;

	if (command) {
		modem_bytes(&d->modem, data, 1, now);
		modem_request(&d->modem, false, now);
		d->modem.byte_at = now + (int64_t)len / 6;
		data++;
		len--;
	}
	e = add(TO_MODEM, d->me, (int64_t)len / 6 + 1);
	e->len = (uint16_t)len;
	memcpy(e->data, data, len);
}

static void modem_to_host(void *ctx, const uint8_t *data, size_t len)
{
	struct event *e = add(FROM_MODEM, ((struct device *)ctx)->me, (int64_t)len / 6 + 1);

	e->len = (uint16_t)len;
	memcpy(e->data, data, len);
}

/* All homes are on the same phase. */
static void modem_on_line(void *ctx, const uint8_t *data, size_t len, int64_t duration)
{
	struct device *d = ctx;
	struct event *e = add(ON_LINE, d->me, duration);

	e->len = (uint16_t)len;
	memcpy(e->data, data, len);
	line_frames++;
	d->begins = now;
	d->ends = now + duration;
	d->collided = false;
	for (unsigned i = HOMES; i < UNITS; i++) {
		if (&device[i] != d && device[i].ends > now) {
			d->collided = device[i].collided = true;
			collisions++;
		}
	}
}

static void line_ends(const struct device *from, const struct event *e)
{
	for (unsigned i = HOMES; i < UNITS; i++) {
		if (&device[i] != from && !from->collided && device[i].ends < from->begins) {
			modem_heard(&device[i].modem, e->data, e->len);
		}
	}
}

static int64_t run_modem(struct device *d, int64_t next)
{
	for (unsigned k = HOMES; k < UNITS; k++) {
		if (k != d->me && device[k].ends > now && now >= device[k].begins + 7) {
			modem_hears(&d->modem, device[k].ends);
		} else if (k != d->me && device[k].ends > now) {
			next = device[k].begins + 7 < next ? device[k].begins + 7 : next;
		}
	}
	modem_run(&d->modem, now);
	return modem_next(&d->modem) < next ? modem_next(&d->modem) : next;
}

/* ---------------------------------- wire ---------------------------------- */

static void on_wire(enum kind kind, struct device *d, const uint8_t *data, size_t len)
{
	while (len) {
		const size_t part = len < 250 ? len : 250;
		struct event *e = add(kind, d->me, 5); /* the same for all, or they would overtake */

		e->len = (uint8_t)part;
		memcpy(e->data, data, part);
		if (kind == TO_SCREEN) {
			e->life = 0;
		}
		data += part;
		len -= part;
	}
}
static void on_write(void *ctx, const uint8_t *data, size_t len) { on_wire(TO_SCREEN, ctx, data, len); }
static void screen_writes(void *ctx, const uint8_t *data, size_t len)
{
	if (((struct device *)ctx)->powered) {
		on_wire(TO_RADIO, ctx, data, len);
	}
}

/* --------------------------- the main processor --------------------------- */

static struct gn_addr address_of(unsigned i)
{
	return (struct gn_addr){{1, 1, 1, (uint8_t)(i % HOMES + 1 + (i < HOMES ? 0 : 128))}};
}

static void on_reply(void *ctx, const struct gn_reply *r)
{
	struct device *d = ctx;
	const uint8_t *text = r->kind == GN_NEXT && r->status == GN_OK ? r->is.mail.text : NULL;

	d->last = *r;
	if (text) {
		memcpy(d->last_bytes, text, r->is.mail.len);
		d->last.is.mail.text = d->last_bytes;
	} else if (r->kind == GN_PAIR_STATE && r->status == GN_OK) {
		for (unsigned i = 0; i < r->is.pairing.count; i++) {
			memcpy(d->last_bytes + 8 * i, r->is.pairing.found[i].id, 8);
			d->last.is.pairing.found[i].id = d->last_bytes + 8 * i;
		}
	}
	d->replies++;
}
static uint8_t last_news;
static unsigned news_count;
static char typed[64];
static unsigned typed_count;
static void on_news(void *ctx, uint8_t news)
{
	(void)ctx;
	last_news = news;
	news_count++;
}
static void on_live(void *ctx, struct gn_addr src, uint8_t type, enum gn_trust trust, const uint8_t *text, size_t len)
{
	(void)ctx, (void)src, (void)type, (void)trust, (void)text, (void)len;
}
static void on_other_key(void *ctx, uint32_t key, bool repeated)
{
	(void)ctx, (void)repeated;
	assert(typed_count < sizeof(typed) - 1);
	typed[typed_count++] = (char)key;
	typed[typed_count] = 0;
}
static void on_silent(void *ctx, bool silent) { (void)ctx, (void)silent; }
static void on_mismatch(void *ctx, uint8_t version)
{
	(void)ctx, (void)version;
	assert(false);
}

/* What src/archive/post.c does, with a memory that never fails. */
static void write_and_fetch(struct device *d)
{
	const struct gn_reply *r = &d->last;
	const bool answered = d->replies > 0;

	if (gn_screen_busy(&d->screen) || now < d->pause) {
		return;
	}
	d->replies = 0;
	switch (answered ? d->step : IDLE) {
	case SENDING:
		if (r->status == GN_OK) {
			d->note[d->open].seq = r->is.seq;
			d->highest = r->is.seq > d->highest ? r->is.seq : d->highest;
		}
		break;
	case ASKING:
		if (r->status == GN_OK) {
			for (unsigned i = 0; i < d->notes; i++) {
				if (d->note[i].seq == r->is.outcome.seq) {
					d->note[i].told = true;
					d->note[i].acknowledged = r->is.outcome.acknowledged;
				}
			}
			d->step = TELLING;
			assert(gn_screen_told(&d->screen, r->is.outcome.seq, now));
			return;
		}
		break;
	case FETCHING:
		if (r->status == GN_OK) {
			const struct gn_mail *m = &r->is.mail;

			if (m->id != d->seen.id || m->seq != d->seen.seq || m->src.b[3] != d->seen.src) {
				assert(m->type == GN_MSG && m->len == 8 && m->trust >= GN_TRUST_FIRST_CONTACT);
				memcpy(&d->received[d->received_count++], m->text, 4);
				d->seen.id = m->id;
				d->seen.seq = m->seq;
				d->seen.src = m->src.b[3];
			}
			d->step = REMOVING;
			assert(gn_screen_remove(&d->screen, m->id, now));
			return;
		}
		break;
	default:
		break;
	}
	for (unsigned i = 0; i < d->notes; i++) {
		if (!d->note[i].seq) {
			uint8_t text[8] = "....here";

			memcpy(text, &d->note[i].what, 4);
			d->open = i;
			d->step = SENDING;
			if (d->asked++ % 3 == 0) { /* or else there may be no room until it has been told */
				assert(gn_screen_send(&d->screen, d->highest, address_of(d->note[i].whom), GN_MSG, false, text, 8,
						      now));
				return;
			}
			break;
		}
	}
	d->pause = now + 200;
	d->step = d->asked++ % 2 ? ASKING : FETCHING;
	assert(d->step == ASKING ? gn_screen_ask(&d->screen, GN_OUTCOME, now) : gn_screen_fetch(&d->screen, 0, now));
}

/* What Bluetooth was told last. */
static char keys_do;
static uint8_t keys_chosen[8];
static void on_keys_seek(void *ctx) { (void)ctx, keys_do = 's'; }
static void on_keys_choose(void *ctx, const uint8_t id[8]) { (void)ctx, keys_do = 'c', memcpy(keys_chosen, id, 8); }
static void on_keys_stop(void *ctx) { (void)ctx, keys_do = 'x'; }
static void on_keys_forget(void *ctx) { (void)ctx, keys_do = 'f'; }

/* ----------------------------------- time --------------------------------- */

static void boot(struct device *d, bool powered)
{
	const struct gn_unit_host host = {
		.ctx = d, .flash = {d, SECTORS, on_read, on_erase, on_program}, .random = on_random,
		.mesh_send = on_mesh_send, .link_send = on_link_send, .write = on_write, .scan = on_scan, .join = on_join,
		.leave = on_leave, .listen = on_listen, .restart = on_restart, .serve = on_serve, .light = on_light, .mains = on_mains,
		.modem_reset = on_modem_reset, .modem_request = on_modem_request, .modem_write = on_modem_write,
		.keys_seek = on_keys_seek, .keys_choose = on_keys_choose, .keys_stop = on_keys_stop, .keys_forget = on_keys_forget};

	d->life++;
	if (d->me >= HOMES && !d->powered) {
		d->modem.ctx = d;
		d->modem.to_host = modem_to_host;
		d->modem.on_line = modem_on_line;
		d->modem.random = modem_rnd;
		d->modem.dead = false;
		modem_power(&d->modem, now);
	}
	d->powered = true;
	d->must_restart = false;
	d->serving = false;
	d->light = false;
	d->light_changes = 0;
	d->joined = -1;
	network_ends(d);
	assert(gn_unit_init(&d->unit, d->me < HOMES ? GN_TERMINAL : GN_ADAPTER, powered, &host, now));
}

static void off(struct device *d)
{
	d->powered = false;
	d->modem.dead = true;
	d->collided = true;
	d->life++;
	d->joined = -1;
	d->serving = false;
	network_ends(d);
}

static void handle(struct device *d, const struct event *e)
{
	uint8_t mac[GN_MAC_SIZE] = {2, 0, 0, 0, 0, e ? e->from : 0};

	if (e && e->kind == TO_SCREEN) {
		for (unsigned i = 0; i < e->len; i++) {
			gn_screen_push(&d->screen, e->data[i], now);
		}
		return;
	}
	if (e && (e->kind == TO_MODEM || e->kind == ON_LINE)) { /* it goes on although the ESP32-C3 has crashed */
		if (e->kind == TO_MODEM) {
			modem_bytes(&d->modem, e->data, e->len, now);
		} else {
			line_ends(d, e);
		}
		return;
	}
	if (!d->powered || (e && e->life != d->life)) {
		return;
	}
	if (setjmp(power)) {
		cut_in = 0;
		boot(d, rnd(2));
		return;
	}
	if (e) {
		switch (e->kind) {
		case MESH:
			gn_unit_mesh(&d->unit, e->data, e->len, e->strength, now);
			break;
		case SENT:
			gn_unit_sent(&d->unit, now);
			break;
		case LINK:
			gn_unit_link(&d->unit, mac, e->data, e->len, now);
			break;
		case FOUND:
			gn_unit_found(&d->unit, (const char *)e->data, e->strength);
			break;
		case SCANNED:
			gn_unit_scanned(&d->unit, now);
			break;
		case JOINED:
			gn_unit_joined(&d->unit, now);
			break;
		case LOST:
			gn_unit_lost(&d->unit, now);
			break;
		case FROM_MODEM:
			gn_unit_modem(&d->unit, e->data, e->len, now);
			break;
		case TO_RADIO:
			gn_unit_bytes(&d->unit, e->data, e->len, now);
			break;
		default:
			assert(false);
		}
	}
	for (int i = 0; gn_unit_next(&d->unit) <= now; i++) {
		assert(i < 50);
		gn_unit_run(&d->unit, now);
	}
	if (d->must_restart) {
		boot(d, false);
	}
}

static void run(int64_t until)
{
	while (now < until) {
		int64_t next = until;
		int first = -1;

		for (unsigned i = 0; i < events; i++) {
			if (first < 0 || event[i].at < event[first].at ||
			    (event[i].at == event[first].at && event[i].order < event[first].order)) {
				first = (int)i;
			}
		}
		if (first >= 0 && event[first].at <= now) {
			const struct event e = event[first];

			event[first] = event[--events];
			handle(&device[e.whom], &e);
			continue;
		}
		if (first >= 0 && event[first].at < next) {
			next = event[first].at;
		}
		for (unsigned i = 0; i < UNITS; i++) {
			struct device *d = &device[i];

			handle(d, NULL);
			if (i >= HOMES) {
				next = run_modem(d, next);
			}
			if (d->powered && gn_unit_next(&d->unit) < next) {
				next = gn_unit_next(&d->unit);
			}
			if (i < HOMES) {
				gn_screen_run(&d->screen, now);
				if (!by_hand) {
					write_and_fetch(d);
					next = d->pause < next ? d->pause : next;
				}
				next = gn_screen_next(&d->screen) < next ? gn_screen_next(&d->screen) : next;
			}
		}
		now = next <= now ? now + 1 : next;
	}
}

static const struct gn_reply *answer(struct device *d, bool asked)
{
	assert(asked);
	d->replies = 0;
	for (int i = 0; !d->replies; i++) {
		assert(i < 5000);
		run(now + 10);
	}
	return &d->last;
}

/* ---------------------------------- tests --------------------------------- */

static void by_hand_now(void)
{
	by_hand = true;
	for (unsigned i = 0; i < HOMES; i++) {
		while (gn_screen_busy(&device[i].screen)) {
			run(now + 10);
		}
	}
}

static void from_now_on(void)
{
	for (unsigned i = 0; by_hand && i < HOMES; i++) {
		device[i].step = IDLE;
		device[i].replies = 0;
	}
	by_hand = false;
}

static const struct gn_status *status(unsigned i)
{
	const struct gn_reply *r = answer(&device[i], gn_screen_ask(&device[i].screen, GN_STATUS, now));

	assert(r->status == GN_OK);
	return &r->is.status;
}

static bool linked(unsigned i)
{
	const struct gn_status *s = status(i);

	/* One or the other. */
	assert(s->iface[GN_PLC].state == 0 && s->iface[GN_MESH].state + s->iface[GN_LINK].state == 3);
	return s->iface[GN_LINK].state == 2;
}

/* What somebody sees who looks at the light: each digit is as many flashes. Starts after a
 * long pause. */
static void read_light(struct device *a, char code[4])
{
	int64_t dark = 0;
	unsigned digit = 0, flashes = 0;
	bool begun = false, was = a->light;

	for (int64_t end = now + 60000; digit < 4; run(now + 10)) {
		assert(now < end);
		if (a->light && !was && begun) {
			flashes++;
		}
		if (a->light) {
			dark = now;
		}
		if (!a->light && dark && now - dark > 700 && flashes) { /* the digit has ended */
			assert(flashes <= 6);
			code[digit++] = (char)('0' + flashes);
			flashes = 0;
		}
		if (!a->light && dark && now - dark > 3000) {
			begun = true;
		}
		was = a->light;
	}
}

static enum gn_pairing_step wait_for(struct device *d, enum gn_pairing_step step)
{
	for (int i = 0; i < 60 && answer(d, gn_screen_ask(&d->screen, GN_PAIR_STATE, now))->is.pairing.step != step; i++) {
		run(now + 300);
	}
	return d->last.is.pairing.step;
}

/* The user of Terminal `t` pairs it with Adapter `a`, which has just been plugged in. */
static bool pair(unsigned t, unsigned a, bool take_over, bool expect)
{
	struct device *d = &device[t], *to = &device[a];
	int found = -1;
	char code[4];

	assert(answer(d, gn_screen_ask(&d->screen, GN_PAIR_SEEK, now))->status == GN_OK);
	run(now + 3500);
	assert(wait_for(d, GN_PAIR_SEEKING) == GN_PAIR_SEEKING);
	for (int i = 0; i < d->last.is.pairing.count; i++) {
		if (!memcmp(d->last.is.pairing.found[i].id, to->unit.is.adapter.pairing.id, 8)) {
			found = i;
		}
	}
	assert((found >= 0) == expect);
	if (!expect) {
		assert(answer(d, gn_screen_ask(&d->screen, GN_PAIR_STOP, now))->status == GN_OK);
		return false;
	}
	assert(answer(d, gn_screen_choose(&d->screen, d->last.is.pairing.found[found].id, take_over, now))->status == GN_OK);
	assert(wait_for(d, GN_PAIR_CODE) == GN_PAIR_CODE);
	read_light(to, code);
	assert(answer(d, gn_screen_enter(&d->screen, code, now))->status == GN_OK);
	assert(wait_for(d, GN_PAIR_DONE) == GN_PAIR_DONE);
	assert(answer(d, gn_screen_ask(&d->screen, GN_PAIR_STOP, now))->status == GN_OK);
	return true;
}

static void begin(void)
{
	const uint8_t nobody[4] = {0};

	for (unsigned i = 0; i < UNITS; i++) {
		struct device *d = &device[i];

		memset(d->chip, 0xFF, sizeof(d->chip));
		d->me = i;
		d->home = i % HOMES;
		d->joined = -1;
		if (i < HOMES) {
			const struct gn_screen_callbacks cb = {d, screen_writes, on_reply, on_news, on_live, on_other_key, on_silent, on_mismatch};

			gn_screen_init(&d->screen, &cb, now);
			boot(d, true);
		}
	}
	for (unsigned i = 0; i < HOMES; i++) {
		assert(memcmp(status(i)->address.b, nobody, 4) == 0);
		assert(answer(&device[i], gn_screen_set_address(&device[i].screen, address_of(i), now))->status == GN_OK);
		run(now + 2000);
		assert(memcmp(status(i)->address.b, address_of(i).b, 4) == 0 && !linked(i));
	}
	for (unsigned i = HOMES; i < UNITS; i++) {
		boot(&device[i], true);
	}
	for (unsigned i = 0; i < HOMES; i++) {
		struct device *a = &device[HOMES + i];
		int64_t from;

		assert(!a->unit.running && !a->serving);
		assert(!a->light);
		pair(i, HOMES + i, false, true);
		assert(gn_auth_is_acquaintance(&a->unit.auth, address_of(i)));
		from = now;
		while (!linked(i)) {
			run(now + 200);
			assert(now - from < 10000);
		}
		assert(a->unit.running && a->serving && a->light);
		assert(memcmp(a->unit.auth.address.b, address_of(HOMES + i).b, 4) == 0);
	}
}

/* The Bluetooth keyboard of the first Terminal. What the wire says in the end is what counts. */
static const struct gn_keys_view *keys_state(void)
{
	assert(answer(&device[0], gn_screen_ask(&device[0].screen, GN_KEYS_STATE, now))->status == GN_OK);
	return &device[0].last.is.keys;
}

static void bluetooth(void)
{
	static const uint8_t near[8] = {1, 2, 3, 4, 5, 6, 7}, far[8] = {1, 9, 9, 9, 9, 9, 9};
	const struct gn_hid_map map = {2, {{0, false, 1, 8, 0, 0xE0}, {0, true, 8, 6, 16, 0}}};
	struct device *d = &device[0];
	struct gn_unit *u = &d->unit;
	const struct gn_keys_view *k = keys_state();
	int64_t from;

	assert(k->step == GN_KEYS_NONE && !k->count);
	assert(answer(d, gn_screen_choose_keys(&d->screen, near, now))->status == GN_BAD); /* nobody has sought */
	assert(answer(d, gn_screen_ask(&d->screen, GN_KEYS_SEEK, now))->status == GN_OK && keys_do == 's');
	gn_unit_keys_found(u, far, -80);
	gn_unit_keys_found(u, near, -40);
	news_count = 0;
	run(now + 100);
	assert(news_count && last_news & GN_NEWS_KEYS);
	k = keys_state();
	assert(k->step == GN_KEYS_SEEKING && k->count == 2 && k->found[0].strength == -40 && k->found[1].strength == -80);
	news_count = 0;
	gn_unit_keys_found(u, near, -40);
	run(now + 3000);
	assert(!(news_count && last_news & GN_NEWS_KEYS)); /* that is nothing new */
	assert(answer(d, gn_screen_choose_keys(&d->screen, near, now))->status == GN_OK);
	assert(keys_do == 'c' && !memcmp(keys_chosen, near, 8) && keys_state()->step == GN_KEYS_ASKING);
	gn_unit_keys_code(u, 40718);
	k = keys_state();
	assert(k->step == GN_KEYS_CODE && k->code == 40718);
	gn_unit_keys_step(u, GN_KEYS_REFUSED);
	k = keys_state();
	assert(k->step == GN_KEYS_REFUSED && !k->code);
	gn_unit_keys_code(u, 1); /* too late */
	assert(keys_state()->step == GN_KEYS_REFUSED);
	/* Leaving switches Bluetooth off after a failure too, and what comes late changes nothing. */
	assert(answer(d, gn_screen_ask(&d->screen, GN_KEYS_STOP, now))->status == GN_OK && keys_do == 'x');
	gn_unit_keys_found(u, near, -40);
	gn_unit_keys_step(u, GN_KEYS_UNSUITABLE);
	k = keys_state();
	assert(k->step == GN_KEYS_NONE && !k->count);
	/* Again, and the user gives up; and again, and nobody does anything. */
	assert(answer(d, gn_screen_ask(&d->screen, GN_KEYS_SEEK, now))->status == GN_OK);
	assert(answer(d, gn_screen_ask(&d->screen, GN_KEYS_STOP, now))->status == GN_OK && keys_do == 'x');
	news_count = last_news = 0;
	gn_unit_keys_step(u, GN_KEYS_NONE);
	run(now + 3000);
	assert(!(last_news & GN_NEWS_KEYS)); /* nobody looks */
	assert(answer(d, gn_screen_ask(&d->screen, GN_KEYS_SEEK, now))->status == GN_OK && keys_do == 's');
	from = now;
	while (keys_do == 's') {
		run(now + 1000);
		assert(now - from < 200000);
	}
	assert(now - from > 170000 && keys_do == 'x' && keys_state()->step == GN_KEYS_NONE);
	/* And now it works. */
	assert(answer(d, gn_screen_ask(&d->screen, GN_KEYS_SEEK, now))->status == GN_OK);
	gn_unit_keys_found(u, near, -40);
	assert(answer(d, gn_screen_choose_keys(&d->screen, near, now))->status == GN_OK);
	gn_unit_keys_code(u, 999999);
	gn_unit_keys_here(u, &map);
	assert(keys_state()->step == GN_KEYS_HERE);
	assert(answer(d, gn_screen_ask(&d->screen, GN_KEYS_STOP, now))->status == GN_OK);
	typed_count = 0;
	for (const char *p = "merhaba"; *p; p++) {
		uint8_t data[8] = {0, 0, (uint8_t)(4 + *p - 'a')};

		gn_unit_keys_report(u, 0, data, 8, now);
		data[2] = 0;
		gn_unit_keys_report(u, 0, data, 8, now);
	}
	run(now + 100);
	assert(!strcmp(typed, "merhaba"));
	typed_count = 0;
	gn_unit_keys_report(u, 0, (const uint8_t[]){0, 0, 0x2A}, 3, now);
	run(now + 650); /* it repeats */
	assert(typed_count > 4 && typed_count < 8 && typed[4] == 0x08);
	gn_unit_keys_step(u, GN_KEYS_AWAY);
	run(now + 100);
	typed_count = 0;
	run(now + 1000);
	assert(!typed_count && keys_state()->step == GN_KEYS_AWAY);
	gn_unit_keys_report(u, 0, (const uint8_t[]){0, 0, 4}, 3, now);
	run(now + 100);
	assert(!typed_count);
	/* It comes back while the user looks for another one. */
	assert(answer(d, gn_screen_ask(&d->screen, GN_KEYS_SEEK, now))->status == GN_OK);
	gn_unit_keys_here(u, &map);
	assert(keys_state()->step == GN_KEYS_SEEKING);
	assert(answer(d, gn_screen_ask(&d->screen, GN_KEYS_STOP, now))->status == GN_OK);
	assert(keys_state()->step == GN_KEYS_HERE);
	assert(answer(d, gn_screen_ask(&d->screen, GN_KEYS_FORGET, now))->status == GN_OK && keys_do == 'f');
	assert(keys_state()->step == GN_KEYS_NONE);
	assert(answer(d, gn_screen_ask(&d->screen, GN_KEYS_STOP, now))->status == GN_OK);

	/* Whoever leaves the pairing with an Adapter is not told about it for ever. */
	assert(answer(d, gn_screen_ask(&d->screen, GN_PAIR_SEEK, now))->status == GN_OK);
	assert(answer(d, gn_screen_ask(&d->screen, GN_PAIR_STOP, now))->status == GN_OK);
	last_news = 0;
	run(now + 5000);
	assert(!(last_news & GN_NEWS_PAIRING));
}

static uint32_t next_what = 1;

static void write_one(unsigned from, unsigned to)
{
	struct device *d = &device[from];

	assert(d->notes < NOTES);
	d->note[d->notes++] = (struct note){.what = next_what++, .whom = (uint8_t)to};
}

static unsigned received(const struct note *n)
{
	const struct device *to = &device[n->whom];
	unsigned there = 0;

	for (unsigned i = 0; i < to->received_count; i++) {
		there += to->received[i] == n->what;
	}
	return there;
}

/* All that has been written is there, once, and its sender knows. Returns how long it took. */
static int64_t all_arrive(int64_t most)
{
	const int64_t from = now;
	bool done = false;

	from_now_on();
	while (!done) {
		if (now - from >= most) {
			for (unsigned i = 0; i < HOMES; i++) {
				for (unsigned k = 0; k < device[i].notes; k++) {
					if (!device[i].note[k].told) {
						printf("%u: %u to %u, number %u\n", i, device[i].note[k].what, device[i].note[k].whom,
						       device[i].note[k].seq);
					}
				}
			}
			fflush(stdout);
			assert(!"in time");
		}
		run(now + 500);
		done = true;
		for (unsigned i = 0; i < HOMES; i++) {
			for (unsigned k = 0; k < device[i].notes; k++) {
				const unsigned there = received(&device[i].note[k]);

				/* It may be acknowledged and not fetched yet. */
				done = done && device[i].note[k].told && there;
				assert(there <= 1 && (!device[i].note[k].told || device[i].note[k].acknowledged));
			}
		}
	}
	by_hand_now();
	return now - from;
}

static void everybody_writes(void)
{
	for (unsigned i = 0; i < HOMES; i++) {
		for (unsigned k = 0; k < HOMES; k++) {
			if (k != i) {
				write_one(i, k);
			}
		}
	}
}

static int64_t until_links(bool up, unsigned homes)
{
	const int64_t from = now;

	by_hand_now();
	for (unsigned i = 0; i < homes; i++) {
		while (linked(i) != up) {
			run(now + 200);
			assert(now - from < 60000);
		}
	}
	return now - from;
}

static void ordinary_life(void)
{
	int64_t with, without, lost, told, back;

	run(now + 400000); /* until they know of each other */
	everybody_writes();
	all_arrive(200000); /* some meet on the powerline, and are repeated after 30 s */
	assert(device[0].unit.auth.week_hours == 0);
	for (unsigned i = 0; i < HOMES; i++) { /* the Terminals rest */
		assert(!device[i].always && status(i)->iface[GN_LINK].neighbours == 1);
	}
	for (unsigned i = HOMES; i < UNITS; i++) {
		off(&device[i]);
	}
	lost = until_links(false, HOMES);
	assert(lost > 8000);
	run(now + 5000);
	/* It comes back for a moment, and this time the Adapters notice. */
	for (unsigned i = HOMES; i < UNITS; i++) {
		device[i].mains = true;
		boot(&device[i], true);
	}
	until_links(true, HOMES);
	run(now + 60000);
	for (unsigned i = HOMES; i < UNITS; i++) {
		assert(device[i].unit.is.adapter.supply == GN_ON_MAINS && device[i].light);
		device[i].mains = false;
	}
	run(now + 60);
	for (unsigned i = HOMES; i < UNITS; i++) { /* a gap so short does nothing */
		device[i].mains = true;
	}
	run(now + 1000);
	for (unsigned i = 0; i < HOMES; i++) {
		assert(linked(i) && device[HOMES + i].light);
	}
	for (unsigned i = HOMES; i < UNITS; i++) {
		device[i].mains = false;
	}
	told = now;
	for (unsigned i = 0; i < HOMES; i++) {
		while (!device[i].always) {
			run(now + 10);
		}
	}
	told = now - told;
	assert(told < 500);
	everybody_writes(); /* at once */
	all_arrive(200000);
	run(now + 1000);
	for (unsigned i = HOMES; i < UNITS; i++) {
		const struct device *a = &device[i];

		assert(!a->light && a->modem.held && a->unit.node.up == 0);
		for (unsigned k = 0; k < UNITS; k++) { /* nobody believes that it is still there */
			struct gn_path path;

			assert(k == i || k >= HOMES ||
			       !gn_router_path(&device[k].unit.node.router, a->unit.auth.address, now, &path));
		}
	}
	for (unsigned i = HOMES; i < UNITS; i += 2) { /* two capacitors last until it is back */
		off(&device[i]);
	}
	for (unsigned i = 0; i < HOMES; i++) {
		assert(!linked(i) && device[i].joined < 0);
	}
	run(now + 5000);
	everybody_writes();
	without = all_arrive(200000);
	assert(without < 15000);
	for (unsigned i = 0; i < HOMES; i++) {
		assert(device[i].unit.rhythm.on);
	}
	for (unsigned i = HOMES; i < UNITS; i++) {
		device[i].mains = true;
		if (!device[i].powered) {
			boot(&device[i], true);
		}
	}
	run(now + 2000);
	everybody_writes(); /* so the Adapters hear the Terminals on the mesh, */
	back = 2000 + until_links(true, HOMES);
	for (unsigned i = HOMES; i < UNITS; i++) { /* no matter whether it had to start again */
		assert(device[i].unit.node.up == (1u << GN_LINK | 1u << GN_PLC | 1u << GN_MESH));
	}
	run(now + 60000);
	for (unsigned i = HOMES; i < UNITS; i++) { /* and that they have left it */
		for (unsigned k = 0; k < HOMES; k++) {
			const struct gn_unit *u = &device[i].unit;
			struct gn_path path;

			for (unsigned n = 0; n < HOMES; n++) {
				assert(!gn_router_path(&u->node.router, device[k].unit.auth.address, now, &path) ||
				       path.iface != GN_MESH ||
				       memcmp(path.next_hop.b, device[n].unit.auth.address.b, GN_ADDR_SIZE) != 0);
			}
		}
		assert(device[i].unit.node.router.iface[GN_PLC].hop_cost == 4);
	}
	all_arrive(400000);
	everybody_writes();
	with = all_arrive(400000);
	printf("unit: 12 messages through the Adapters in %.1f s, without them in %.1f s; %.1f s until the link is given up, "
	       "%.2f s if the Adapter says so, %.1f s until it is back\n",
	       (double)with / 1000, (double)without / 1000, (double)lost / 1000, (double)told / 1000, (double)back / 1000);
}

static void others(void)
{
	struct device *a = &device[HOMES];

	by_hand_now();
	/* It is somebody's, and has only restarted: nobody can pair with it. */
	boot(a, false);
	until_links(true, HOMES);
	pair(1, HOMES, false, false);
	/* The neighbour may use it, too: nobody else notices, and either one works. */
	off(a);
	run(now + 20000);
	boot(a, true);
	until_links(true, HOMES);
	pair(1, HOMES, false, true);
	run(now + 5000);
	until_links(true, HOMES);
	assert(device[1].joined == HOMES && device[0].joined == HOMES && a->unit.is.adapter.stations.count == 2);
	assert(status(1)->adapters == 2);
	run(now + 60000);
	everybody_writes();
	all_arrive(400000);
	/* The neighbour goes home, where the own one is stronger. */
	by_hand_now();
	gn_unit_lost(&device[1].unit, now);
	device[1].joined = -1;
	run(now + 20000);
	assert(linked(1) && device[1].joined == HOMES + 1);
	/* Terminal 2 stands next to it and takes it away from everybody. */
	device[2].home = 0;
	off(a);
	run(now + 20000);
	boot(a, true);
	pair(2, HOMES, true, true);
	run(now + 20000);
	assert(linked(2) && device[2].joined == HOMES && !linked(0));
	/* It has another address than the one this Terminal has at home, and everybody gets to know it. */
	assert(memcmp(a->unit.auth.address.b, address_of(HOMES + 2).b, 3) == 0 && a->unit.auth.address.b[3] == 3 + 32 + 128);
	assert(!a->unit.node.introduced || a->unit.node.announced); /* it does not take the old one for known */
	run(now + 60000);
	everybody_writes();
	all_arrive(400000);
	run(now + 900000);
	assert(a->unit.node.introduced);
	by_hand_now();
	device[2].home = 2;
	gn_unit_lost(&device[2].unit, now);
	device[2].joined = -1;
	run(now + 20000);
	assert(linked(2) && device[2].joined == HOMES + 2);
	off(a);
	run(now + 20000);
	boot(a, true);
	pair(0, HOMES, true, true);
	run(now + 20000);
	until_links(true, HOMES);
	assert(memcmp(a->unit.auth.address.b, address_of(HOMES).b, 3) == 0 && a->unit.auth.address.b[3] == 1 + 32 + 128);
}

/* The homes hear nothing of each other's Wi-Fi: all goes over the powerline. */
static void powerline(void)
{
	int64_t with, first;

	by_hand_now();
	apart = true;
	for (unsigned i = 0; i < HOMES; i++) {
		assert(device[i].home == i && gn_plc_up(&device[HOMES + i].unit.is.adapter.plc, now));
		if (device[i].joined >= 0 && device[device[i].joined].home != i) {
			gn_unit_lost(&device[i].unit, now);
			device[i].joined = -1;
		}
	}
	run(now + 30000);
	until_links(true, HOMES);
	everybody_writes(); /* they do not know yet that everything has changed */
	first = all_arrive(3600000);
	everybody_writes();
	everybody_writes();
	with = all_arrive(300000);
	for (unsigned i = HOMES; i < UNITS; i++) {
		assert(!device[i].modem.unasked && !device[i].unit.is.adapter.plc.refused);
	}
	/* What the modem has not sent is offered again, and what it has is not. */
	{
		struct gn_unit *u = &device[HOMES].unit;
		struct gn_plc_host *host = &u->is.adapter.plc.host;
		uint8_t packet[GN_PLC_MAX], again[GN_PLC_MAX];
		unsigned count;
		size_t len;

		write_one(0, 1);
		while (!u->is.adapter.waiting.count || u->is.adapter.plc.sending) {
			run(now + 1);
		}
		count = u->is.adapter.waiting.count;
		len = host->take(host->ctx, packet);
		host->done(host->ctx, false);
		assert(len && u->is.adapter.waiting.count == count);
		assert(host->take(host->ctx, again) == len && memcmp(packet, again, len) == 0);
		host->done(host->ctx, true);
		assert(u->is.adapter.waiting.count == count - 1);
		all_arrive(300000);
	}
	/* One modem dies. The others go on, and its home is reached again when it is back. */
	device[HOMES + 1].modem.dead = true;
	write_one(0, 1);
	write_one(2, 3);
	from_now_on();
	run(now + 200000);
	by_hand_now();
	assert(received(&device[2].note[device[2].notes - 1]) == 1 && received(&device[0].note[device[0].notes - 1]) == 0);
	assert(!gn_plc_up(&device[HOMES + 1].unit.is.adapter.plc, now));
	device[HOMES + 1].modem.dead = false;
	all_arrive(3600000);
	printf("unit: over the powerline alone, 12 messages in %.1f s at first, then 24 in %.1f s\n", (double)first / 1000,
	       (double)with / 1000);
	apart = false;
	run(now + 60000);
}

/* A message to an Adapter is refused, and does not fill anything. */
static void to_an_adapter(void)
{
	struct device *d = &device[0];
	uint32_t seq;
	uint8_t hours;

	by_hand_now();
	assert(answer(d, gn_screen_send(&d->screen, d->highest, address_of(HOMES + 1), GN_MSG, false, (const uint8_t *)"Hi", 2,
					now))->status == GN_OK);
	seq = d->last.is.seq;
	d->highest = seq;
	hours = device[0].unit.auth.week_hours;
	run(now + 6000000);
	assert(device[0].unit.auth.week_hours != hours);
	assert(answer(d, gn_screen_ask(&d->screen, GN_OUTCOME, now))->status == GN_NONE);
	assert(status(0)->waiting == 1);
}

static void chaos(unsigned rounds)
{
	from_now_on();
	loss = 10;
	forgetful = true;
	for (unsigned i = HOMES; i < UNITS; i++) {
		device[i].modem.garbles = 50;
		device[i].modem.hangs = 200;
		device[i].modem.forgets = 2;
	}
	for (unsigned i = 0; i < rounds; i++) {
		struct device *d = &device[rnd(UNITS)];

		if (d->me >= HOMES && rnd(2)) { /* a short gap, or the beginning of a long one */
			d->mains = !d->mains;
			run(now + rnd(rnd(2) ? 300 : 6000));
			d->mains = d->mains || rnd(2);
		}
		switch (rnd(12)) {
		case 0:
		case 1:
			if (d->powered) {
				off(d);
			} else {
				boot(d, true);
			}
			break;
		case 2:
			if (d->powered) {
				boot(d, false); /* a crash */
			}
			break;
		case 3:
			cut_in = 1 + rnd(12); /* whoever writes next */
			break;
		case 4:
			device[rnd(HOMES)].home = rnd(HOMES);
			break;
		case 5: /* nonsense */
			if (d->powered) {
				struct event *e = add(rnd(2) ? MESH : LINK, d->me, 0);

				e->len = (uint8_t)rnd(251);
				e->from = (uint8_t)rnd(HOMES);
				on_random(NULL, e->data, e->len);
				if (rnd(2)) {
					memcpy(e->data, GN_PAIRING_MAGIC, 4);
				} else if (rnd(2)) {
					e->data[0] = 0;
				}
			}
			break;
		case 7:
			apart = !apart;
			break;
		case 8:
			d = &device[HOMES + rnd(HOMES)];
			if (d->powered && rnd(2)) {
				d->modem.dead = !d->modem.dead;
			} else if (d->powered) {
				modem_boot(&d->modem, 1, now);
			}
			break;
		case 6: /* nobody asked */
			if (d->powered && d->me < HOMES) {
				add((enum kind)(SCANNED + rnd(3)), d->me, 0);
			}
			break;
		default:
			{
				const unsigned from = rnd(HOMES);

				write_one(from, (from + 1 + rnd(HOMES - 1)) % HOMES);
			}
			break;
		}
		/* Being associated ends with distance. */
		for (unsigned k = 0; k < HOMES; k++) {
			if (device[k].joined >= 0 && !in_reach(&device[k], &device[device[k].joined])) {
				device[k].joined = -1;
				add(LOST, k, 3000);
			}
		}
		run(now + rnd(rnd(4) ? 5000 : 60000));
	}
	loss = 2;
	forgetful = false;
	cut_in = 0;
	apart = false;
	for (unsigned i = HOMES; i < UNITS; i++) {
		device[i].modem.garbles = device[i].modem.hangs = device[i].modem.forgets = 0;
		device[i].modem.dead = !device[i].powered;
	}
	for (unsigned i = 0; i < UNITS; i++) {
		device[i].home = i % HOMES;
		device[i].mains = true;
		if (device[i].joined >= 0 && !in_reach(&device[i], &device[device[i].joined])) {
			device[i].joined = -1;
			add(LOST, i, 3000);
		}
		if (!device[i].powered) {
			boot(&device[i], true);
		}
	}
	all_arrive(8ll * 3600 * 1000);
	run(now + 60000);
	until_links(true, HOMES);
}

/* ------------------------------ the link alone ---------------------------- */

static struct {
	unsigned scans, joins, leaves, hellos;
	char name[17];
	struct gn_pairing_link link[2];
	size_t count;
} asked;

static void asks_scan(void *ctx) { (void)ctx, asked.scans++; }
static void asks_leave(void *ctx) { (void)ctx, asked.leaves++; }
static void asks_join(void *ctx, const char *name, const char *passphrase)
{
	(void)ctx, (void)passphrase;
	asked.joins++;
	strcpy(asked.name, name);
}
static void asks_send(void *ctx, const uint8_t *data, size_t len)
{
	(void)ctx;
	assert(len == GN_HELLO_SIZE && !memcmp(data, gn_hello, len));
	asked.hellos++;
}
static size_t asks_links(void *ctx, struct gn_pairing_link links[GN_MAX_LINKS])
{
	(void)ctx;
	memcpy(links, asked.link, asked.count * sizeof(*links));
	return asked.count;
}

/* All that is due until then, and nothing that is not. */
static void let(struct gn_tether *t, int64_t *at, int64_t until)
{
	while (gn_tether_next(t) <= until) {
		*at = gn_tether_next(t) > *at ? gn_tether_next(t) : *at;
		gn_tether_run(t, *at);
	}
	*at = until;
}

static void both_found(struct gn_tether *t, int64_t at, const char name[2][17])
{
	gn_tether_found(t, name[0], -70);
	gn_tether_found(t, "GRIDNET-00000000", -10);
	gn_tether_found(t, name[1], -40);
	gn_tether_scanned(t, at);
}

static void link_alone(void)
{
	const struct gn_link_host host = {NULL, asks_scan, asks_join, asks_leave, asks_send, asks_links};
	struct gn_tether t;
	char name[2][17], passphrase[33];
	int64_t at = 0;

	for (uint8_t i = 0; i < 2; i++) {
		asked.link[i].address = (struct gn_addr){{1, 1, 1, (uint8_t)(129 + i)}};
		memset(asked.link[i].key, i + 1, GN_KEY_SIZE);
		gn_pairing_wifi(&asked.link[i], name[i], passphrase);
	}
	gn_tether_init(&t, &host, 0);
	let(&t, &at, 100000);
	assert(asked.scans == 0); /* paired with nobody */
	asked.count = 2;
	gn_tether_paired(&t, asked.link[1].address, at);
	let(&t, &at, 101000);
	assert(asked.scans == 1 && asked.leaves == 0);
	let(&t, &at, 115999); /* the driver has forgotten to answer */
	assert(asked.scans == 1);
	let(&t, &at, 116000);
	assert(asked.scans == 2);
	both_found(&t, at, (const char(*)[17])name);
	assert(asked.joins == 1 && !strcmp(asked.name, name[1]));
	let(&t, &at, 125999); /* and again */
	assert(asked.leaves == 0 && asked.scans == 2);
	let(&t, &at, 126000);
	assert(asked.leaves == 1 && asked.scans == 3);
	both_found(&t, at, (const char(*)[17])name); /* the other one, then */
	assert(asked.joins == 2 && !strcmp(asked.name, name[0]));
	gn_tether_joined(&t, at);
	let(&t, &at, 142999); /* it is mute */
	assert(!t.up && asked.hellos == 4 && asked.leaves == 1);
	let(&t, &at, 143000);
	assert(asked.leaves == 2 && asked.scans == 4 && !t.up);
	both_found(&t, at, (const char(*)[17])name); /* neither is to be tried */
	assert(asked.joins == 2);
	let(&t, &at, 185999);
	both_found(&t, at, (const char(*)[17])name);
	assert(asked.joins == 2);
	let(&t, &at, 196100); /* a minute is over for the first */
	both_found(&t, at, (const char(*)[17])name);
	assert(asked.joins == 3 && !strcmp(asked.name, name[1]));
	gn_tether_joined(&t, at);
	gn_tether_heard(&t, at);
	let(&t, &at, 199099);
	assert(!t.up);
	let(&t, &at, 199100);
	assert(t.up);
	gn_tether_lost(&t, at); /* and back in time: nobody notices */
	assert(gn_tether_next(&t) <= at);
	let(&t, &at, 200000);
	assert(asked.scans == 9);
	both_found(&t, at, (const char(*)[17])name);
	assert(asked.joins == 4 && !strcmp(asked.name, name[1])); /* being lost is no reason to shun it */
	gn_tether_joined(&t, at);
	gn_tether_heard(&t, at);
	let(&t, &at, 215000);
	assert(t.up);
	gn_tether_heard(&t, at);
	gn_tether_lost(&t, at);
	let(&t, &at, 222999);
	assert(t.up);
	let(&t, &at, 223000);
	assert(!t.up);
	let(&t, &at, 231000);
	both_found(&t, at, (const char(*)[17])name);
	gn_tether_joined(&t, at);
	gn_tether_heard(&t, at);
	assert(asked.leaves == 2);
	gn_tether_paired(&t, asked.link[0].address, at); /* from now on this one, though it is weaker */
	assert(asked.leaves == 3);
	let(&t, &at, 233000);
	both_found(&t, at, (const char(*)[17])name);
	assert(!strcmp(asked.name, name[0]));
}

/* Twelve wait, and one that nobody has reported is given up after a second. */
static void air_alone(void)
{
	static struct gn_air a;
	const struct gn_claim always = {0};
	uint8_t packet[GN_PACKET_MAX] = {0};
	size_t len;

	for (uint8_t i = 0; i < GN_AIR_WAITING; i++) {
		packet[5] = i;
		assert(gn_air_add(&a, packet, 100u + i, always));
	}
	assert(!gn_air_add(&a, packet, 100, always) && a.dropped == 1);
	for (uint8_t i = 0; i < 3; i++) {
		const uint8_t *frame;

		assert(gn_air_due(&a) <= i * 1000);
		frame = gn_air_next(&a, &device[0].unit.node, GN_MESH, i * 1000, &len);
		assert(frame && frame[5] == i && len == 98u + i);
		assert(!gn_air_next(&a, &device[0].unit.node, GN_MESH, i * 1000 + 999, &len));
		assert(gn_air_due(&a) == i * 1000 + 1000);
	}
	gn_air_sent(&a);
	assert(gn_air_due(&a) <= 2000);
	gn_air_clear(&a);
	assert(gn_air_due(&a) == GN_NEVER && !gn_air_next(&a, &device[0].unit.node, GN_MESH, 9000, &len));
}

static unsigned hours_known(unsigned i, unsigned k)
{
	const struct gn_auth *a = &device[i].unit.auth;

	for (size_t j = 0; j < GN_MAX_PEERS; j++) {
		if (a->peer[j].flags && !memcmp(a->peer[j].rec.addr.b, address_of(k).b, 4)) {
			return a->peer[j].rec.hours;
		}
	}
	return 0;
}

/* Nobody writes to anybody, but the Terminals say that they are there, which counts towards being an
 * acquaintance. */
static void they_show_themselves(void)
{
	unsigned before[UNITS][HOMES];

	by_hand_now();
	for (unsigned i = 0; i < UNITS; i++) {
		for (unsigned k = 0; k < HOMES; k++) {
			before[i][k] = hours_known(i, k);
		}
	}
	for (unsigned i = 0; i < HOMES; i++) {
		assert(!status(i)->mail);
	}
	run(now + 8 * (int64_t)3600000);
	for (unsigned i = 0; i < UNITS; i++) {
		for (unsigned k = 0; k < HOMES; k++) {
			assert(i == k || before[i][k] >= 22 || hours_known(i, k) >= before[i][k] + 2);
			assert(before[i][k] >= 20 || hours_known(i, k) <= before[i][k] + 4);
		}
	}
	for (unsigned i = 0; i < HOMES; i++) { /* nobody is shown that */
		assert(!status(i)->mail);
	}
}

int main(int argc, char **argv)
{
	link_alone();
	air_alone();
	if (argc > 1) {
		state = (uint32_t)atoi(argv[1]) * 7919 + 1;
	}
	begin();
	bluetooth();
	ordinary_life();
	powerline();
	others();
	chaos(argc > 2 ? (unsigned)atoi(argv[2]) : 400);
	they_show_themselves();
	to_an_adapter();
	printf("unit: %u messages, %u losses of power while writing, %u frames on the mesh, %u on links, "
	       "%u on the powerline with %u collisions, %.1f hours\n", next_what - 1,
	       cuts, frames, link_frames, line_frames, collisions, (double)now / 3.6e6);
	return 0;
}
