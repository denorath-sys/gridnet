/* SPDX-License-Identifier: GPL-3.0-only */
/* The driver of the powerline modem against a modem that follows the manual (modem.h): what goes
 * out and when; faults of the modem and of the wires to it; and several on one line, which must
 * share it. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modem.h"
#include "plc.h"

#define STATIONS 8
#define EVENTS 512

static uint32_t state = 1;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

static int64_t now = 1;
static uint32_t order;

static struct event {
	int64_t at;
	uint32_t order;
	int whom;
	enum { TO_HOST, TO_MODEM, AIR } kind;
	size_t len;
	uint8_t data[260];
} event[EVENTS];
static unsigned events;

static struct station {
	struct gn_plc plc;
	struct modem modem;
	int me;
	bool reset, request;
	uint8_t queue[64][GN_PLC_MAX];
	size_t queue_len[64];
	unsigned from, count, finished, offered;
	unsigned heard, mangled;
	int64_t busy_until; /* does not look at anything: it writes to its flash */
	uint8_t last[GN_PLC_MAX];
	size_t last_len;
	int64_t wire_free;
	/* what it has on the line */
	int64_t begins, ends;
	bool collided;
} station[STATIONS];
static unsigned stations;
static unsigned collisions, on_air;
static uint32_t line_garbles;
static int64_t line_busy;

static struct event *add(int whom, int kind, int64_t at, const uint8_t *data, size_t len)
{
	struct event *e = &event[events++];

	assert(events < EVENTS);
	*e = (struct event){.at = at, .order = order++, .whom = whom, .len = len};
	e->kind = kind == 0 ? TO_HOST : kind == 1 ? TO_MODEM : AIR;
	memcpy(e->data, data, len);
	return e;
}

/* 57600 baud: 5.76 characters in a ms. */
static int64_t on_wire(size_t len) { return (int64_t)(len * 1000 + 5759) / 5760; }

static void on_reset(void *ctx, bool on)
{
	struct station *s = ctx;

	assert(on != s->reset);
	s->reset = on;
	modem_reset(&s->modem, on, now);
}
static void on_request(void *ctx, bool on)
{
	struct station *s = ctx;

	s->request = on;
	modem_request(&s->modem, on, now);
}
static void on_write(void *ctx, const uint8_t *data, size_t len, bool command)
{
	struct station *s = ctx;

	assert(command == (len > 1));
	if (command) {
		assert(s->request && len <= 260 && data[0] == 2 && len == 5u + data[1]);
		modem_bytes(&s->modem, data, 1, now); /* the rest is not later than it accepts */
		on_request(s, false);
		s->modem.byte_at = now + on_wire(len) - 1;
		add(s->me, TO_MODEM, now + on_wire(len), data + 1, len - 1);
	} else {
		add(s->me, TO_MODEM, now + 1, data, len);
	}
}
static size_t on_take(void *ctx, uint8_t *out)
{
	struct station *s = ctx;

	assert(!s->offered);
	if (!s->count) {
		return 0;
	}
	s->offered = 1;
	memcpy(out, s->queue[s->from], s->queue_len[s->from]);
	return s->queue_len[s->from];
}
static void on_done(void *ctx, bool finished)
{
	struct station *s = ctx;

	assert(s->offered);
	s->offered = 0;
	if (finished) {
		s->from = (s->from + 1) % 64;
		s->count--;
		s->finished++;
	}
}

/* Each packet is as many bytes as its first one says, plus some, and all of them follow from it. */
static size_t packet(uint8_t *out, uint8_t seed, size_t len)
{
	out[0] = (uint8_t)len;
	out[1] = seed;
	for (size_t i = 2; i < len; i++) {
		out[i] = (uint8_t)(out[i - 1] * 5u + 1 + i / 7);
	}
	return len;
}
static void on_heard(void *ctx, const uint8_t *data, size_t len)
{
	struct station *s = ctx;
	uint8_t want[GN_PLC_MAX];

	s->heard++;
	assert(len <= GN_PLC_MAX && len > 0);
	if (len < 2 || packet(want, data[1], len) != data[0] || memcmp(want, data, len) != 0) {
		s->mangled++;
	}
	memcpy(s->last, data, len);
	s->last_len = len;
}
static uint32_t on_random(void *ctx, uint32_t max) { return (void)ctx, rnd(max + 1); }
static uint32_t modem_rnd(void *ctx, uint32_t below) { return (void)ctx, rnd(below); }

static void to_host(void *ctx, const uint8_t *data, size_t len)
{
	struct station *s = ctx;
	int64_t at = now + on_wire(len);

	at = at < s->wire_free ? s->wire_free : at;
	s->wire_free = at;
	add(s->me, TO_HOST, at, data, len);
}

static void on_line(void *ctx, const uint8_t *data, size_t len, int64_t duration)
{
	struct station *s = ctx;

	assert(duration >= gn_plc_airtime(len) / 1000 - 1 && duration <= gn_plc_airtime(len) / 1000 + 2);
	on_air++;
	line_busy += duration;
	s->begins = now;
	s->ends = now + duration;
	s->collided = false;
	for (unsigned i = 0; i < stations; i++) {
		struct station *t = &station[i];

		if (t != s && t->ends > now) {
			collisions += !t->collided + 0u;
			collisions += !s->collided + 0u;
			t->collided = s->collided = true;
		}
	}
	add(s->me, AIR, s->ends, data, len);
}

static void put(struct station *s, uint8_t seed, size_t len)
{
	const unsigned at = (s->from + s->count) % 64;

	assert(s->count < 64);
	s->queue_len[at] = packet(s->queue[at], seed, len);
	s->count++;
}

static void run(int64_t until)
{
	while (now < until) {
		int64_t next = until;
		int first = -1;

		for (unsigned i = 0; i < events; i++) {
			struct event *e = &event[i];

			if (e->kind == TO_HOST && e->at < station[e->whom].busy_until) {
				e->at = station[e->whom].busy_until;
			}
			if (first < 0 || e->at < event[first].at || (e->at == event[first].at && e->order < event[first].order)) {
				first = (int)i;
			}
		}
		if (first >= 0 && event[first].at <= now) {
			struct event e = event[first];
			struct station *s = &station[e.whom];

			event[first] = event[--events];
			if (e.kind == TO_HOST) {
				gn_plc_bytes(&s->plc, e.data, e.len, now);
				gn_plc_run(&s->plc, s->count > 0, now);
			} else if (e.kind == TO_MODEM) {
				modem_bytes(&s->modem, e.data, e.len, now);
			} else {
				for (unsigned i = 0; i < stations; i++) {
					if (i != (unsigned)e.whom && !s->collided && station[i].ends < s->begins) {
						if (line_garbles && !rnd(line_garbles)) {
							e.data[rnd((uint32_t)e.len)] ^= 1;
						}
						modem_heard(&station[i].modem, e.data, e.len);
					}
				}
			}
			continue;
		}
		next = first >= 0 && event[first].at < next ? event[first].at : next;
		for (unsigned i = 0; i < stations; i++) {
			struct station *s = &station[i];
			int64_t at;

			/* It takes 7 ms to know that something begins. */
			for (unsigned k = 0; k < stations; k++) {
				if (k != i && station[k].ends > now) {
					if (now >= station[k].begins + 7) {
						modem_hears(&s->modem, station[k].ends);
					} else {
						next = station[k].begins + 7 < next ? station[k].begins + 7 : next;
					}
				}
			}
			modem_run(&s->modem, now);
			for (int n = 0; now >= s->busy_until && gn_plc_next(&s->plc, s->count > 0) <= now; n++) {
				assert(n < 20);
				gn_plc_run(&s->plc, s->count > 0, now);
			}
			at = gn_plc_next(&s->plc, s->count > 0);
			at = at < s->busy_until ? s->busy_until : at;
			next = at < next ? at : next;
			at = modem_next(&s->modem);
			next = at < next ? at : next;
		}
		/* What has come of that may be due already. */
		for (unsigned i = 0; i < events; i++) {
			next = event[i].at < next ? event[i].at : next;
		}
		now = next < now ? now : next;
	}
}

static void begin(unsigned n)
{
	memset(station, 0, sizeof(station));
	events = 0;
	collisions = on_air = 0;
	line_busy = 0;
	line_garbles = 0;
	stations = n;
	for (unsigned i = 0; i < n; i++) {
		struct station *s = &station[i];
		const struct gn_plc_host host = {s, on_reset, on_request, on_write, on_take, on_done, on_heard, on_random};

		s->me = (int)i;
		s->modem.ctx = s;
		s->modem.to_host = to_host;
		s->modem.on_line = on_line;
		s->modem.random = modem_rnd;
		s->begins = s->ends = -1;
		modem_power(&s->modem, now);
		gn_plc_init(&s->plc, &host, now);
	}
}

static bool ready(const struct station *s) { return s->plc.state == GN_PLC_READY; }

/* ---------------------------------- tests --------------------------------- */

static void ordinary(void)
{
	struct station *a = &station[0], *b = &station[1];
	int64_t from;
	const unsigned resets = 1;

	begin(2);
	assert(a->reset && !gn_plc_up(&a->plc, now));
	from = now;
	while (!ready(a) || !ready(b)) {
		run(now + 1);
		assert(now - from < 200);
	}
	assert(gn_plc_up(&a->plc, now) && a->modem.layer == 0 && a->modem.line[7] == 18 && a->modem.resets == resets + 1);
	/* From the shortest to the longest, each once and as it was. */
	for (size_t len = 1; len <= GN_PLC_MAX; len += len < 5 || len > 245 ? 1 : 9) {
		const unsigned heard = b->heard;

		put(a, (uint8_t)len, len < 2 ? 2 : len);
		from = now;
		while (b->heard == heard) {
			run(now + 5);
			assert(now - from < 1500);
		}
		assert(b->heard == heard + 1 && !b->mangled);
		run(now + 700);
		assert(a->finished == b->heard);
	}
	assert(!collisions && !a->plc.refused && !a->plc.resets && !a->modem.unasked && !a->modem.given_up);
	/* The longest goes out in half a second, after up to 0.2 s of waiting. */
	put(a, 3, GN_PLC_MAX);
	from = now;
	run(now + 1);
	while (a->count) {
		run(now + 1);
	}
	assert(now - from < 720 && now - from > 420);
	/* Left alone it is asked once a minute whether it is still there. */
	{
		const unsigned was = a->modem.sent;

		run(now + 600000);
		assert(a->modem.sent == was && ready(a) && !a->plc.resets);
	}
	printf("plc: a packet of %d bytes is through in %lld ms\n", GN_PLC_MAX, (long long)(now - from - 600000));
}

/* It loses its settings, dies, comes back. */
static void trouble(void)
{
	struct station *a = &station[0], *b = &station[1];
	unsigned heard;
	int64_t from;

	begin(2);
	run(now + 1000);
	/* A watchdog in the modem, with and without its settings, just before a packet. */
	for (int i = 0; i < 40; i++) {
		if (i % 2) {
			modem_defaults(&a->modem);
		}
		modem_boot(&a->modem, 1, now);
		run(now + rnd(200));
		put(a, (uint8_t)i, 30);
		run(now + 3000);
		assert(ready(a) && a->count == 0 && gn_plc_up(&a->plc, now));
	}
	assert(b->heard == 40 && !b->mangled);
	/* It says nothing of that: the next status tells. */
	modem_defaults(&a->modem);
	put(a, 1, 40);
	run(now + 3000);
	assert(b->heard == 41 && a->modem.layer == 0 && a->modem.line[7] == 18);
	/* Only the settings for the line: we ask for them each minute. */
	a->modem.line[7] = 31;
	run(now + 61000);
	assert(a->modem.line[7] == 18 && ready(a));
	/* It hangs: found out by itself, and reset. */
	a->modem.hung = true;
	from = now;
	while (a->modem.hung) {
		run(now + 10);
		assert(now - from < 70000 && gn_plc_up(&a->plc, now));
	}
	run(now + 1000);
	assert(ready(a) && a->plc.resets == 1);
	/* It is dead for an hour. */
	a->modem.dead = true;
	put(a, 9, 40);
	run(now + 5000);
	assert(gn_plc_up(&a->plc, now));
	run(now + 60000);
	assert(!gn_plc_up(&a->plc, now));
	{
		const unsigned resets = a->plc.resets;

		run(now + 3600000);
		assert(a->plc.resets - resets < 70 && a->plc.resets - resets > 40); /* and is tried each minute */
	}
	heard = b->heard;
	a->modem.dead = false;
	run(now + 70000);
	assert(gn_plc_up(&a->plc, now) && b->heard == heard + 1 && a->count == 0);
	/* It does not take what we say. Then nothing goes out. */
	begin(2);
	a->modem.refuses_settings = true;
	put(a, 9, 40);
	run(now + 300000);
	assert(!ready(a) && !a->modem.sent && a->count == 1);
	a->modem.refuses_settings = false;
	run(now + 70000);
	assert(ready(a) && a->modem.sent == 1);
	/* Hot: it refuses, and is left alone for a while. */
	a->modem.warmth = 3;
	put(a, 9, 40);
	heard = a->plc.resets;
	run(now + 60000);
	assert(a->count == 1 && a->plc.temperature == 3 && a->plc.resets == heard);
	a->modem.warmth = 0;
	run(now + 12000);
	assert(a->count == 0);
	a->modem.warmth = 2; /* warm: slower */
	for (int i = 0; i < 10; i++) {
		put(a, 9, 40);
	}
	from = now;
	while (a->count) {
		run(now + 10);
	}
	assert(now - from > 18000 && now - from < 30000);
	a->modem.warmth = 0;
	/* Louder than we said: that is a fault, and it is started again. */
	run(now + 5000);
	a->modem.louder = true;
	heard = a->plc.resets;
	put(a, 9, 40);
	run(now + 1000);
	assert(a->plc.resets == heard + 1 && a->count == 0);
	a->modem.louder = false;
	run(now + 1000);
	/* An empty hand, and one that has too much. */
	gn_plc_run(&a->plc, true, now + 5000);
	assert(!a->request);
	gn_plc_run(&a->plc, true, now + 5300);
	assert(a->request);
	run(now + 6000);
	assert(ready(a) && !a->request);
}

/* We write to the flash meanwhile, and answer too late: nothing is there twice. */
static void slow(void)
{
	struct station *a = &station[0], *b = &station[1];

	begin(2);
	run(now + 1000);
	for (int i = 0; i < 300; i++) {
		put(a, (uint8_t)i, 2 + rnd(250));
		if (rnd(3) == 0) {
			put(b, (uint8_t)i, 2 + rnd(250));
		}
		for (int64_t end = now + 4000; now < end; run(now + rnd(300))) {
			struct station *s = &station[rnd(2)];

			if (s->busy_until < now) {
				s->busy_until = now + rnd(400);
			}
		}
	}
	run(now + 5000);
	printf("plc: with a processor that is busy up to 400 ms at a time, %u of %u arrived, %u were sent, %u resets\n",
	       a->heard + b->heard, a->finished + b->finished, a->modem.sent + b->modem.sent, a->plc.resets + b->plc.resets);
	assert(!a->count && !b->count && !a->mangled && !b->mangled);
	assert(a->plc.resets + b->plc.resets == 0);
	assert(a->modem.sent + b->modem.sent == a->finished + b->finished);
	/* Two have met each other now and then, and nothing else was lost. */
	assert(a->heard + b->heard + collisions >= a->finished + b->finished);
}

/* A damaged packet, whose contents are a stranger's choice, holds what would be a reason to begin again.
 * What follows in the same piece must not go anywhere. */
static void reset_within(void)
{
	const uint8_t sent_too_loud[] = {2, 3, 0x25, 0x7C, 0, 0, 0xA4, 0};
	struct station *s = &station[0];
	uint8_t wire[500] = {2, 255, 0x26, 0, 20, 0, 0};
	unsigned sum = 0;

	begin(1);
	run(now + 5000);
	put(s, 7, 100);
	while (!s->plc.sending) {
		run(now + 1);
	}
	memcpy(wire + 40, sent_too_loud, sizeof(sent_too_loud));
	for (unsigned i = 1; i < 258; i++) {
		sum += wire[i];
	}
	wire[258] = (uint8_t)sum;
	wire[259] = (uint8_t)(sum >> 8);
	wire[200] ^= 0x10;
	memcpy(wire + 260, wire, 240);
	wire[260] = 3;
	gn_plc_bytes(&s->plc, wire, 250, now);
	gn_plc_bytes(&s->plc, wire + 250, 250, now);
	assert(s->plc.state == GN_PLC_RESET && s->plc.len <= sizeof(s->plc.rx));
	run(now + 20000);
	assert(ready(s));
}

/* Everything on the wires is broken now and then, and the modem hangs, forgets, and restarts. */
static void chaos(unsigned rounds)
{
	unsigned finished = 0, heard = 0, mangled = 0, resets = 0;

	begin(3);
	for (unsigned i = 0; i < stations; i++) {
		station[i].modem.garbles = 20;
		station[i].modem.forgets = 2;
		station[i].modem.hangs = 200;
	}
	line_garbles = 20;
	for (unsigned i = 0; i < rounds; i++) {
		struct station *s = &station[rnd(stations)];
		uint8_t noise[300];

		if (s->count < 30) {
			put(s, (uint8_t)i, 2 + rnd(250));
		}
		if (rnd(10) == 0) {
			modem_boot(&s->modem, 1, now);
		}
		if (rnd(10) == 0) { /* noise on the wire, with something that looks like a beginning */
			for (size_t k = 0; k < sizeof(noise); k++) {
				noise[k] = (uint8_t)(rnd(3) ? rnd(256) : 2 + rnd(5));
			}
			gn_plc_bytes(&s->plc, noise, 1 + rnd(rnd(4) ? 40 : sizeof(noise)), now);
		}
		if (rnd(5) == 0 && s->busy_until < now) {
			s->busy_until = now + rnd(400);
		}
		run(now + rnd(3000));
	}
	for (unsigned i = 0; i < stations; i++) {
		station[i].modem.garbles = station[i].modem.forgets = station[i].modem.hangs = 0;
	}
	line_garbles = 0;
	run(now + 200000);
	for (unsigned i = 0; i < stations; i++) {
		assert(ready(&station[i]) && !station[i].count);
		finished += station[i].finished;
		heard += station[i].heard;
		mangled += station[i].mangled;
		resets += station[i].plc.resets;
	}
	printf("plc: with everything broken now and then, %u packets out, %u on the line, %u heard by two each, %u of them mangled, "
	       "%u resets\n",
	       finished, on_air, heard, mangled, resets);
	assert(heard > finished && mangled < heard / 5 && mangled > 0);
}

/* All have something to say, always. */
static void crowd(unsigned n, size_t len, unsigned least)
{
	const int64_t from = now + 1000;
	unsigned most = 0, fewest = 1000000, good = 0;

	begin(n);
	run(from);
	while (now < from + 600000) {
		for (unsigned i = 0; i < n; i++) {
			if (station[i].count < 3) {
				put(&station[i], (uint8_t)rnd(256), len);
			}
		}
		run(now + 100);
	}
	for (unsigned i = 0; i < n; i++) {
		most = station[i].finished > most ? station[i].finished : most;
		fewest = station[i].finished < fewest ? station[i].finished : fewest;
		good += station[i].heard;
	}
	good = good / (n - 1);
	printf("plc: %u that never stop, %zu bytes: %u of %u packets survive, the line is used %lld%% of the time, %u to %u each\n",
	       n, len, good, on_air, (long long)line_busy * 100 / 600000, fewest, most);
	assert(good * 100 >= on_air * least && most < 2 * fewest);
}

/* Byte by byte, with nobody on the other side but us. */
static struct {
	struct gn_plc plc;
	bool request;
	unsigned taken, done, finished, heard, written, acks;
} hand;

static void hand_reset(void *ctx, bool on) { (void)ctx, (void)on; }
static void hand_request(void *ctx, bool on) { (void)ctx, hand.request = on; }
static void hand_write(void *ctx, const uint8_t *data, size_t len, bool command)
{
	(void)ctx;
	hand.written += command;
	hand.acks += len == 1 && data[0] == 6;
	hand.request = hand.request && !command;
}
static size_t hand_take(void *ctx, uint8_t *out) { return (void)ctx, hand.taken++, memset(out, 7, 5), 5; }
static void hand_done(void *ctx, bool finished) { (void)ctx, hand.done++, hand.finished += finished; }
static void hand_heard(void *ctx, const uint8_t *data, size_t len)
{
	(void)ctx;
	assert(len == 2 && data[0] == 0x55 && data[1] == 0x66);
	hand.heard++;
}
static uint32_t hand_random(void *ctx, uint32_t max) { return (void)ctx, (void)max, 0; }

static void says(const void *data, size_t len) { gn_plc_bytes(&hand.plc, data, len, now); }
/* A frame with `wrong` added to its sum. */
static void frame(uint8_t begin, uint8_t command, const uint8_t *data, uint8_t len, uint16_t wrong)
{
	uint8_t f[260] = {begin, len, command};
	uint16_t sum = (uint16_t)(command + len);

	for (unsigned i = 0; i < len; i++) {
		sum = (uint16_t)(sum + data[i]);
	}
	sum = (uint16_t)(sum + wrong);
	memcpy(f + 3, data, len);
	f[3 + len] = (uint8_t)sum;
	f[4 + len] = (uint8_t)(sum >> 8);
	says(f, 5u + len);
}
static void later(int ms)
{
	now += ms;
	gn_plc_run(&hand.plc, true, now);
}
/* It is asked, and says `status`. */
static void asked(uint8_t status)
{
	const uint8_t s[] = {0x3F, status};

	assert(hand.request && hand.plc.transfer == GN_PLC_ASKED);
	says(s, 2);
}
static void acknowledged(void) { says("\x06", 1); }

static void hand_begin(void)
{
	static const uint8_t none[1] = {0};
	const struct gn_plc_host host = {NULL,	    hand_reset, hand_request, hand_write,
					 hand_take, hand_done,	hand_heard,   hand_random};
	struct gn_plc *p = &hand.plc;

	memset(&hand, 0, sizeof(hand));
	gn_plc_init(p, &host, now);
	later(10);
	frame(2, 0x3E, none, 1, 0);
	for (int i = 0; i < 4; i++) {
		static const uint8_t v[] = {0x01, 0xAD, 0xB0, 0x01, 0x9A, 0x28, 0x0E, 18, 0, 0, 0x02, 0x35, 0x9B, 0x58};

		later(1);
		asked(0x18);
		acknowledged();
		if (i % 2 == 0) {
			frame(2, 0x09, none, 0, 0);
		} else if (i == 1) {
			frame(2, 0x0D, v, sizeof(v), 0);
		} else {
			frame(2, 0x0D, none, 1, 0);
		}
	}
	assert(p->state == GN_PLC_READY && !hand.taken && hand.written == 4);
}

static void by_hand(void)
{
	static const uint8_t sent[] = {18 << 2, 0, 0}, sent_warm[] = {18 << 2 | 2, 0, 0}, loud[] = {19 << 2, 0, 0};
	static const uint8_t packet_heard[] = {0, 20, 0, 0, 0x55, 0x66}, busy = 4, hot = 0x0B, wrong = 3;
	struct gn_plc *p = &hand.plc;

	hand_begin();
	/* What the status says. */
	later(1);
	asked(0xC0);
	assert(!hand.taken && !hand.request);
	later(9999);
	assert(!hand.request);
	later(1);
	for (uint8_t bit = 2; bit <= 4; bit = (uint8_t)(bit * 2)) {
		const uint32_t was = p->busy;

		asked(bit);
		assert(!hand.taken && !hand.request && p->busy == was + 1);
		later(19);
		assert(!hand.request);
		later(1);
	}
	/* A packet, for which it has more time than for anything else. */
	asked(0);
	assert(hand.taken == 1 && !hand.request);
	acknowledged();
	later(900);
	assert(!hand.done);
	frame(2, 0x25, sent_warm, 3, 0);
	assert(hand.done == 1 && hand.finished == 1 && p->temperature == 2);
	later(1999);
	assert(!hand.request);
	later(1);
	/* The first copy of what it says about the next one was lost, and is the same. */
	for (int i = 0; i < 2; i++) {
		asked(0);
		acknowledged();
		frame(i ? 3 : 2, 0x25, sent, 3, 0);
		assert(hand.finished == 2u + (unsigned)i);
		later(20);
	}
	/* It does not take one. */
	asked(0);
	acknowledged();
	frame(2, 0x27, &busy, 1, 0);
	assert(hand.done == 4 && hand.finished == 3);
	later(20);
	asked(0);
	acknowledged();
	frame(2, 0x27, &hot, 1, 0);
	assert(hand.done == 5 && hand.finished == 3 && !p->refused);
	later(9999);
	assert(!hand.request);
	later(1);
	asked(0);
	acknowledged();
	frame(2, 0x27, &wrong, 1, 0);
	assert(hand.done == 6 && hand.finished == 4 && p->refused == 1);
	hand_begin();
	/* It has not understood: at once, and not after half a second. */
	later(1);
	asked(0);
	says("\x15", 1);
	assert(hand.done == 1 && !hand.finished);
	later(20);
	/* What did not work before something did is forgotten. */
	for (int k = 0; k < 3; k++) {
		for (int i = 0; i < 3; i++) {
			asked(0);
			says("\x15", 1);
			later(20);
		}
		asked(0);
		acknowledged();
		frame(2, 0x25, sent, 3, 0);
		later(20);
	}
	assert(!p->resets && p->state == GN_PLC_READY);
	hand_begin();
	/* Something heard: once if it is said again, twice if there were two. Then a pause. */
	hand.acks = 0;
	frame(2, 0x26, packet_heard, 6, 0);
	frame(3, 0x26, packet_heard, 6, 0);
	assert(hand.heard == 1 && hand.acks == 2 && p->snr == 20);
	frame(2, 0x26, packet_heard, 6, 0);
	assert(hand.heard == 2);
	later(19);
	assert(!hand.request);
	later(1);
	assert(hand.request);
	/* Each byte of the sum counts, and what was no frame hides none. */
	hand.acks = 0;
	frame(2, 0x26, packet_heard, 6, 1);
	later(51);
	frame(2, 0x26, packet_heard, 6, 256);
	later(51);
	assert(hand.heard == 2 && !hand.acks);
	says("\x02", 1);
	frame(2, 0x26, packet_heard, 6, 0);
	assert(hand.heard == 3);
	/* The beginning of a frame that goes no further. */
	hand_begin();
	says("\x02\xC8", 2);
	later(51);
	asked(0);
	assert(hand.taken == 1);
	/* Louder than it may be; and what was still on the wire does not hide that it has reset. */
	acknowledged();
	frame(2, 0x25, loud, 3, 0);
	assert(hand.finished == 1 && p->state == GN_PLC_RESET);
	hand_begin();
	later(1);
	asked(0);
	acknowledged();
	{
		uint8_t both[10] = {2, 3, 0x25, 19 << 2, 0, 0, 0x25 + 3 + (19 << 2), 0, 2, 200};

		says(both, 10);
	}
	assert(p->state == GN_PLC_RESET);
	later(10);
	frame(2, 0x3E, &busy, 1, 0);
	assert(p->state == GN_PLC_CONFIGURING);
	/* After a silence several may want to at once: not all at the same moment. */
	begin(1);
	run(now + 1000);
	{
		int64_t least = 1000, most = 0;

		for (int i = 0; i < 100; i++) {
			const int64_t from = now;

			put(&station[0], 1, 20);
			while (!station[0].request) {
				run(now + 1);
			}
			least = now - from < least ? now - from : least;
			most = now - from > most ? now - from : most;
			run(now + 2000);
		}
		assert(least < 20 && most > 150 && most <= 202);
	}
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc > 1) {
		state = (uint32_t)atoi(argv[1]) * 7919 + 1;
	}
	by_hand();
	ordinary();
	trouble();
	slow();
	crowd(2, 100, 80);
	crowd(8, 100, 45);
	crowd(8, 251, 45);
	reset_within();
	chaos(argc > 2 ? (unsigned)atoi(argv[2]) : 3000);
	return 0;
}
