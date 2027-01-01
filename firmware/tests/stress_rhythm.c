/* SPDX-License-Identifier: GPL-3.0-only */
/* The common clock (../src/unit/rhythm.c): a house without mains, 36 flats with a Terminal each,
 * whole gn_units. Their clocks run at different speeds, a radio that sleeps hears nothing, frames
 * collide, and only the flats beside, above and below are in reach.
 *     stress_rhythm [seed] */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unit.h"

#define WIDE 6
#define FLATS (WIDE * WIDE)
#define SECTORS 28
#define FRAMES 256
#define NEVER INT64_MAX
#define SECOND 1000000 /* everything here is in us */
#define SLOT 20

static uint32_t state = 1;
static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

static struct flat {
	struct gn_unit unit;
	uint8_t chip[SECTORS][GN_SECTOR_SIZE];
	unsigned me;
	bool powered, listening;
	int64_t zero;	 /* when it has started */
	int32_t ppm;	 /* its clock is fast by so much */
	int64_t wake_at; /* its task */
	int64_t since, listened;
} flat[FLATS];

static struct frame {
	enum { FREE, WAITING, ON_AIR, GONE } is; /* GONE: until nothing that is on the air overlaps it */
	unsigned from;
	int64_t at, ends;
	uint8_t len, data[250];
	bool deaf[FLATS]; /* was not listening at its beginning */
} frame[FRAMES];

static int64_t now = SECOND;
static uint32_t loss;
static bool wall; /* between the left and the right half of the house */
static unsigned sent, clocks, collisions;

static int64_t local(const struct flat *f) { return 1 + (now - f->zero) / 1000 + (now - f->zero) / 1000 * f->ppm / 1000000; }
static int64_t global(const struct flat *f, int64_t ms) { return f->zero + (ms - 1) * 1000 - (ms - 1) * f->ppm / 1000; }

static bool in_reach(unsigned a, unsigned b)
{
	const int x = abs((int)(a % WIDE) - (int)(b % WIDE)), y = abs((int)(a / WIDE) - (int)(b / WIDE));

	return x + y == 1 && !(wall && (a % WIDE < WIDE / 2) != (b % WIDE < WIDE / 2));
}

/* ----------------------------------- host --------------------------------- */

static bool on_read(void *ctx, uint32_t addr, void *data, size_t len)
{
	memcpy(data, &((struct flat *)ctx)->chip[0][0] + addr, len);
	return true;
}
static bool on_erase(void *ctx, uint32_t sector)
{
	memset(((struct flat *)ctx)->chip[sector], 0xFF, GN_SECTOR_SIZE);
	return true;
}
static bool on_program(void *ctx, uint32_t addr, const void *data, size_t len)
{
	memcpy(&((struct flat *)ctx)->chip[0][0] + addr, data, len);
	return true;
}
static void on_random(void *ctx, uint8_t *out, size_t len)
{
	(void)ctx;
	while (len--) {
		*out++ = (uint8_t)rnd(256);
	}
}
static void on_mesh_send(void *ctx, const uint8_t *data, size_t len)
{
	for (unsigned i = 0; i < FRAMES; i++) {
		if (frame[i].is == FREE) {
			frame[i].is = WAITING;
			frame[i].from = ((struct flat *)ctx)->me;
			frame[i].at = now + 50 + rnd(16) * SLOT;
			frame[i].len = (uint8_t)len;
			memcpy(frame[i].data, data, len);
			sent++;
			clocks += len == GN_CLOCK_SIZE;
			return;
		}
	}
	assert(!"room for frames");
}
static void on_listen(void *ctx, bool always)
{
	struct flat *f = ctx;

	if (f->listening) {
		f->listened += now - f->since;
	}
	f->listening = always;
	f->since = now;
}
static void on_link_send(void *ctx, const uint8_t *mac, const uint8_t *data, size_t len)
{
	(void)ctx, (void)mac, (void)data, (void)len;
	assert(false);
}
static void on_write(void *ctx, const uint8_t *data, size_t len) { (void)ctx, (void)data, (void)len; }
static void on_nothing(void *ctx) { (void)ctx; }
static void on_join(void *ctx, const char *name, const char *passphrase)
{
	(void)ctx, (void)name, (void)passphrase;
	assert(false);
}

/* ----------------------------------- time --------------------------------- */

static struct gn_addr address_of(unsigned i) { return (struct gn_addr){{10, 0, 1, (uint8_t)(i + 1)}}; }

/* A task wakes up with a tick, of 10 ms. */
static void plan(struct flat *f)
{
	const int64_t next = gn_unit_next(&f->unit), at = local(f);

	f->wake_at = next <= at ? now : global(f, (next + 9) / 10 * 10) + rnd(1500);
	f->wake_at = f->wake_at <= now ? now + 100 : f->wake_at;
}

static void do_all(struct flat *f)
{
	for (int i = 0; i == 0 || gn_unit_next(&f->unit) <= local(f); i++) {
		assert(i < 50);
		gn_unit_run(&f->unit, local(f));
	}
	plan(f);
}

static void power(unsigned i, bool on)
{
	struct flat *f = &flat[i];
	const struct gn_unit_host host = {
		.ctx = f, .flash = {f, SECTORS, on_read, on_erase, on_program}, .random = on_random, .mesh_send = on_mesh_send,
		.link_send = on_link_send, .write = on_write, .scan = on_nothing, .join = on_join, .leave = on_nothing,
		.listen = on_listen, .restart = on_nothing};

	f->powered = on;
	on_listen(f, false);
	if (on) {
		f->zero = now;
		assert(gn_unit_init(&f->unit, GN_TERMINAL, true, &host, local(f)));
		do_all(f);
	}
}

static void take_part(unsigned i)
{
	static struct gn_storage storage;
	struct flat *f = &flat[i];
	const struct gn_flash flash = {f, SECTORS, on_read, on_erase, on_program};
	uint8_t seed[GN_SEED_SIZE];

	f->me = i;
	f->ppm = (int32_t)rnd(2001) - 1000;
	memset(f->chip, 0xFF, sizeof(f->chip));
	on_random(NULL, seed, sizeof(seed));
	assert(gn_storage_mount(&storage, &flash) && gn_storage_set_identity(&storage, address_of(i), seed));
	power(i, true);
}

static void on_air(struct frame *f)
{
	for (unsigned i = 0; i < FRAMES; i++) {
		const struct frame *o = &frame[i];

		if (o->is == ON_AIR && o->at <= now - SLOT && (o->from == f->from || in_reach(o->from, f->from))) {
			f->at = o->ends + 50 + rnd(16) * SLOT;
			return;
		}
	}
	f->is = ON_AIR;
	f->ends = now + 192 + 8 * (f->len + 43);
	for (unsigned i = 0; i < FLATS; i++) {
		f->deaf[i] = !flat[i].powered || !flat[i].listening;
	}
}

static void arrives(struct frame *f)
{
	bool heard[FLATS] = {false};

	f->is = GONE;
	for (unsigned i = 0; i < FLATS; i++) {
		heard[i] = flat[i].powered && in_reach(f->from, i) && !f->deaf[i] && flat[i].listening && rnd(100) >= loss;
		for (unsigned k = 0; k < FRAMES && heard[i]; k++) {
			const struct frame *o = &frame[k];

			if (o != f && o->is >= ON_AIR && o->ends > f->at && o->at < f->ends && (o->from == i || in_reach(o->from, i))) {
				heard[i] = false;
				collisions++;
			}
		}
	}
	for (unsigned i = 0; i < FRAMES; i++) {
		if (frame[i].is == GONE && frame[i].ends < now - 5000) {
			frame[i].is = FREE;
		}
	}
	if (flat[f->from].powered) {
		gn_unit_sent(&flat[f->from].unit, local(&flat[f->from]));
		do_all(&flat[f->from]);
	}
	for (unsigned i = 0; i < FLATS; i++) {
		if (heard[i]) {
			gn_unit_mesh(&flat[i].unit, f->data, f->len, -60, local(&flat[i]));
			do_all(&flat[i]);
		}
	}
}

static void run(int64_t us)
{
	const int64_t until = now + us;

	for (;;) {
		struct flat *f = NULL;
		struct frame *e = NULL;
		int64_t at = until;

		for (unsigned i = 0; i < FLATS; i++) {
			if (flat[i].powered && flat[i].wake_at < at) {
				f = &flat[i];
				at = f->wake_at;
			}
		}
		for (unsigned i = 0; i < FRAMES; i++) {
			const int64_t when = frame[i].is == WAITING ? frame[i].at : frame[i].is == ON_AIR ? frame[i].ends : NEVER;

			if (when < at) {
				e = &frame[i];
				at = when;
			}
		}
		now = at > now ? at : now;
		if (e && e->is == WAITING) {
			on_air(e);
		} else if (e) {
			arrives(e);
		} else if (f) {
			do_all(f);
		} else {
			return;
		}
	}
}

/* ---------------------------------- tests --------------------------------- */

/* By how many ms the clocks differ, of neighbours or of all. */
static int64_t apart(bool all)
{
	int64_t most = 0;

	for (unsigned a = 0; a < FLATS; a++) {
		for (unsigned b = 0; b < a; b++) {
			if (flat[a].powered && flat[b].powered && (all || in_reach(a, b))) {
				const int64_t d = llabs(local(&flat[a]) + flat[a].unit.rhythm.offset - local(&flat[b]) -
							flat[b].unit.rhythm.offset);

				most = d > most ? d : most;
			}
		}
	}
	return most;
}

static double until_together(double most)
{
	const int64_t from = now;

	while (apart(false) > 25) {
		run(SECOND / 10);
		assert((double)(now - from) / SECOND < most);
	}
	return (double)(now - from) / SECOND;
}

/* How much of the time the radios listen, in percent. */
static double listening(int64_t us)
{
	const int64_t from = now;
	int64_t sum = 0;

	for (unsigned i = 0; i < FLATS; i++) {
		on_listen(&flat[i], flat[i].listening);
		flat[i].listened = 0;
	}
	run(us);
	for (unsigned i = 0; i < FLATS; i++) {
		on_listen(&flat[i], flat[i].listening);
		sum += flat[i].listened;
	}
	return 100.0 * (double)sum / (double)(now - from) / FLATS;
}

static void write_to(unsigned from, unsigned to)
{
	const uint8_t text[] = "Is anybody there?";
	uint32_t seq;

	assert(gn_node_send(&flat[from].unit.node, address_of(to), GN_MSG, text, sizeof(text), false, &seq,
			    local(&flat[from])) == 0);
	do_all(&flat[from]);
}

/* What the Terminal's other processor does when told of news. Until then the outcome is not in flash, and a message would
 * be sent once more after a restart. */
static void take_outcomes(struct flat *f)
{
	struct gn_console *c = &f->unit.is.terminal.console;

	for (unsigned i = 0; i < c->outcomes; i++) {
		assert(c->outcome[i].acknowledged);
		gn_storage_settled(&f->unit.storage, c->outcome[i].seq);
	}
	c->outcomes = 0;
}

/* Each writes `each` messages to anybody, nearly at once. Until 19 of 20 are there and their senders know; the
 * last ones may have to wait for a repetition long after. */
static double letters(unsigned each)
{
	const int64_t from = now;
	int64_t most = 0;
	unsigned left = 1;

	for (unsigned i = 0; i < FLATS; i++) {
		for (unsigned k = 0; k < each; k++) {
			write_to(i, (i + 1 + rnd(FLATS - 1)) % FLATS);
			run(SECOND / 50);
		}
	}
	while (left) {
		run(SECOND);
		left = 0;
		for (unsigned i = 0; i < FLATS; i++) {
			left += flat[i].unit.node.outbox_count;
			take_outcomes(&flat[i]);
		}
		most = !most && left <= each * FLATS / 20 ? now - from : most;
		if (!most && now - from > 400 * (int64_t)SECOND) {
			printf("%u of %u left, loss %u\n", left, each * FLATS, loss);
			assert(!"in time");
		}
		assert(now - from < 7200 * (int64_t)SECOND);
	}
	return (double)most / SECOND;
}

static int by_size(const void *a, const void *b)
{
	const double x = *(const double *)a, y = *(const double *)b;

	return (x > y) - (x < y);
}

/* One at a time: how long half of them take, there and back. */
static double one_letter(void)
{
	double took[41];

	for (unsigned i = 0; i < 41; i++) {
		const int64_t from = now;
		const unsigned a = rnd(FLATS);

		write_to(a, (a + 1 + rnd(FLATS - 1)) % FLATS);
		while (flat[a].unit.node.outbox_count) {
			run(SECOND / 10);
		}
		took[i] = (double)(now - from) / SECOND;
		take_outcomes(&flat[a]);
		run(20 * SECOND + rnd(SECOND));
	}
	qsort(took, 41, sizeof(took[0]), by_size);
	return took[20];
}

static uint8_t *say(uint8_t frame_of[GN_CLOCK_SIZE], uint8_t hops, int64_t clock)
{
	memcpy(frame_of, GN_CLOCK_MAGIC, 4);
	frame_of[4] = hops;
	for (unsigned i = 0; i < 8; i++) {
		frame_of[5 + i] = (uint8_t)((uint64_t)clock >> (56 - 8 * i));
	}
	return frame_of;
}

/* Somebody wants flat 0 to stay awake until its battery is empty: calls, a clock that jumps ahead, strange frames.
 * How much of the time it listens. */
static double attacked(int64_t us)
{
	struct flat *f = &flat[0];
	uint8_t bad[GN_CLOCK_SIZE];
	int64_t from;

	for (unsigned pass = 0; pass < 2; pass++) { /* first until the allowance is used up */
		on_listen(f, f->listening);
		f->listened = 0;
		from = now;
		while (now - from < us) {
			const int64_t clock = local(f) + f->unit.rhythm.offset;

			if (f->listening) {
				if (rnd(3) == 0) {
					on_random(NULL, bad, sizeof(bad));
					memcpy(bad, GN_CLOCK_MAGIC, rnd(5));
				} else {
					say(bad, (uint8_t)rnd(256), clock + (rnd(4) ? 0 : rnd(90)));
				}
				gn_unit_mesh(&f->unit, bad, rnd(20) ? sizeof(bad) : rnd(sizeof(bad)) + 1, -60, local(f));
				do_all(f);
			}
			run(SECOND / 20);
		}
		on_listen(f, f->listening);
	}
	return 100.0 * (double)f->listened / (double)(now - from);
}

/* A clock that nobody can have is not believed, or it would overflow. The highest possible one is, and soon begins
 * again: nobody may be left behind. */
static void alone(void)
{
	struct flat *f = &flat[0];
	struct gn_rhythm *r = &f->unit.rhythm;
	uint8_t bad[GN_CLOCK_SIZE];
	const int64_t offset = r->offset;

	gn_unit_mesh(&f->unit, say(bad, 0, INT64_MAX), sizeof(bad), -60, local(f));
	gn_unit_mesh(&f->unit, say(bad, 0, INT64_MIN), sizeof(bad), -60, local(f));
	gn_unit_mesh(&f->unit, say(bad, 0, INT64_MAX / 8 + 1), sizeof(bad), -60, local(f));
	assert(r->offset == offset);
	gn_unit_mesh(&f->unit, say(bad, 0, INT64_MAX / 8 / GN_CYCLE * GN_CYCLE - 60000), sizeof(bad), -60, local(f));
	assert(r->offset > INT64_MAX / 9);
	do_all(f);
	run(40 * SECOND);
	assert(apart(true) < 1000 && flat[FLATS - 1].unit.rhythm.offset > INT64_MAX / 9);
	run(40 * SECOND);
	assert(apart(true) < 1000 && llabs(flat[FLATS - 1].unit.rhythm.offset) < INT64_MAX / 1000);
}

int main(int argc, char **argv)
{
	double together, rest, first, second, bad, merged, late, single, under_attack;
	unsigned dropped = 0;

	if (argc > 1) {
		state = (uint32_t)atoi(argv[1]) * 7919 + 1;
	}
	/* The mains fails, and all begin within ten seconds. */
	setvbuf(stdout, NULL, _IOLBF, 0);
	loss = 5;
	for (unsigned i = 0; i < FLATS; i++) {
		take_part(i);
		run(rnd(SECOND / 2));
	}
	together = until_together(30);
	run(720 * (int64_t)SECOND); /* until all have said that they are there */
	assert(apart(false) <= 25);
	rest = listening(1200 * (int64_t)SECOND);
	assert(rest < 11);
	first = letters(4);
	second = letters(4);
	single = one_letter();
	assert(single < 8);
	loss = 15;
	bad = letters(4);
	/* Two halves that have never heard of each other, and somebody opens the door. */
	wall = true;
	for (unsigned i = 0; i < FLATS; i++) {
		if (i % WIDE < WIDE / 2) {
			power(i, false);
		}
	}
	run(3 * SECOND + rnd(SECOND));
	for (unsigned i = 0; i < FLATS; i++) {
		if (i % WIDE < WIDE / 2) {
			power(i, true);
		}
	}
	run(300 * (int64_t)SECOND);
	assert(apart(true) > 1000 && apart(false) <= 25);
	wall = false;
	merged = until_together(600);
	/* One that has been away for long, and its clock is ahead of all. */
	power(0, false);
	run(60 * SECOND);
	power(0, true);
	flat[0].unit.rhythm.offset += 86400777;
	late = until_together(60);
	assert(flat[1].unit.rhythm.offset > 80000000);
	letters(1);
	under_attack = attacked(3600 * (int64_t)SECOND);
	assert(under_attack < 25);
	alone();
	letters(1);
	for (unsigned i = 0; i < FLATS; i++) {
		dropped += flat[i].unit.mesh.dropped;
	}
	printf("rhythm: %u flats have one clock after %.1f s, two houses after %.0f s, and after %.0f s that of one who comes later; "
	       "their radios listen %.1f %% of the time, and %.1f %% if somebody wants to empty the battery\n", FLATS, together,
	       merged, late, rest, under_attack);
	printf("rhythm: a message takes %.1f s there and back; of %u at once 95 %% take %.0f s at first, then %.0f s, "
	       "and %.0f s if 15 %% is lost; %u frames, %u of them the time, "
	       "%u receptions collided, %u frames had no room\n", single, 4 * FLATS, first, second, bad, sent, clocks, collisions, dropped);
	return 0;
}
