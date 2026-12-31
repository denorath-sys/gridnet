/* SPDX-License-Identifier: GPL-3.0-only */
#include "rhythm.h"

#include <string.h>

/* ms */
#define NEVER INT64_MAX
#define GUARD 30	/* for clocks that differ a little, and tasks that wake up late */
#define GUARD_MORE 10	/* for each cycle in which nobody has said the time */
#define GUARD_MAX 100
#define SPREAD 60	/* so that not all begin at once */
#define GAP 8		/* between two frames of ours */
#define WRONG 10	/* somebody whose clock is behind by more should know */
#define OTHER 40	/* and if it differs by more, there may be more like that */
#define HOPS 6		/* how far a call goes */
#define CALLS 3		/* it is easily missed */
#define LATE (SPREAD + 10) /* by now a frame that is not urgent should be out, or we call for it, too */
#define CALL_AGAIN 20
#define ALLOWANCE 600000 /* at most, and it grows by: */
#define ALLOWANCE_PART 10 /* a tenth of the time */
#define SETTLE (GN_CYCLE + 500)
#define SEARCH 120000	/* between two searches */
#define ANSWER 20
#define SPREAD_NEWS 50
#define TELL_AGAIN 200
#define TIMES_FORMER 3
#define ON_AIR 1	/* our own frame */
/* A clock that gets there begins again with 0, at the same moment for all and between the same windows. Nobody is up for so
 * long, but somebody could say so. */
#define HIGHEST (INT64_MAX / 8 / GN_CYCLE * GN_CYCLE)

static uint32_t any(struct gn_rhythm *r, uint32_t max) { return r->random(r->ctx, max); }
static int64_t start(const struct gn_rhythm *r) { return r->window * GN_CYCLE - r->offset; }
static int64_t opens(const struct gn_rhythm *r) { return start(r) - r->guard; }
static int64_t closes(const struct gn_rhythm *r) { return start(r) + GN_OPEN + r->guard; }

static void begin_again(struct gn_rhythm *r)
{
	if (r->now + r->offset >= HIGHEST) {
		r->offset -= HIGHEST;
		r->window -= HIGHEST / GN_CYCLE;
	}
}

/* The window to look at from now on. */
static void plan(struct gn_rhythm *r)
{
	const int64_t clock = r->now + r->offset;
	const int64_t silent = (r->now - r->heard) / GN_CYCLE * GUARD_MORE;

	r->window = clock / GN_CYCLE + (clock % GN_CYCLE >= GN_OPEN);
	r->guard = GUARD + (uint32_t)(silent > GUARD_MAX - GUARD ? GUARD_MAX - GUARD : silent);
	r->clock_in = any(r, SPREAD);
	r->send_in = any(r, SPREAD);
	r->clock_out = false;
	r->call = r->calls = 0;
}

/* Because of what somebody says, whom we cannot check. */
static void be_kept_awake(struct gn_rhythm *r, int64_t until)
{
	const int64_t more = until - (r->awake_until > r->now ? r->awake_until : r->now);

	if (more > 0 && more <= r->allowance) {
		r->allowance -= more;
		r->awake_until = until;
	}
}

static void stay_awake(struct gn_rhythm *r, int64_t time)
{
	if (r->now + time > r->awake_until) {
		r->awake_until = r->now + time;
	}
}

static bool should_listen(const struct gn_rhythm *r)
{
	return r->on && (r->now < r->awake_until || (r->now >= opens(r) && r->now < closes(r)));
}

void gn_rhythm_init(struct gn_rhythm *r, uint32_t (*random)(void *ctx, uint32_t max), void *ctx, int64_t now)
{
	memset(r, 0, sizeof(*r));
	r->random = random;
	r->ctx = ctx;
	r->now = r->heard = r->settled = r->awake_until = now;
	r->offset = -now; /* it begins with 0, so that whoever is new follows the others */
	r->search_at = r->tell_at = NEVER;
	r->told_at = now - TELL_AGAIN;
	r->allowance = ALLOWANCE;
	plan(r);
}

void gn_rhythm_switch(struct gn_rhythm *r, bool on, int64_t now)
{
	if (on == r->on) {
		return;
	}
	r->now = now;
	r->on = on;
	r->tell_at = NEVER;
	memset(r->former, 0, sizeof(r->former));
	r->search_at = NEVER;
	if (on) {
		r->heard = now;
		r->settled = now + SETTLE;
		r->awake_until = r->open_until = r->gap_until = now;
		stay_awake(r, 3 * GN_CYCLE);
		r->search_at = now + SEARCH + any(r, SEARCH / 10);
		plan(r);
	}
	r->awake = should_listen(r);
}

static void tell(struct gn_rhythm *r, uint32_t within, bool must)
{
	if (must || (r->tell_at == NEVER && r->now - r->told_at >= TELL_AGAIN)) {
		r->tell_at = r->now + 1 + any(r, within);
		r->must_tell = must;
	}
}

static void follow(struct gn_rhythm *r, int64_t ahead)
{
	if (ahead > OTHER) {
		if (r->now >= r->settled) {
			const int64_t old = (r->now + r->offset) % GN_CYCLE;

			r->former[r->next_former].at = r->now + GN_CYCLE - old + any(r, SPREAD);
			r->former[r->next_former].left = TIMES_FORMER;
			r->next_former = (uint8_t)((r->next_former + 1) % GN_FORMER);
			be_kept_awake(r, r->now + (TIMES_FORMER + 1) * GN_CYCLE);
		}
		r->offset += ahead;
		r->open_until = r->now;
		plan(r);
		tell(r, SPREAD_NEWS, true); /* whoever is awake */
	} else {
		r->offset += ahead;
	}
}

/* Somebody has something to send. */
static void answer_call(struct gn_rhythm *r, uint8_t hops)
{
	if (r->now < opens(r) || r->now >= closes(r)) {
		return;
	}
	be_kept_awake(r, closes(r) + GN_CYCLE);
	if (hops > r->call + 1 && hops <= HOPS && r->awake_until >= closes(r) + GN_CYCLE) {
		r->call = (uint8_t)(hops - 1);
		r->calls = CALLS;
		tell(r, CALL_AGAIN, true);
	}
}

bool gn_rhythm_hear(struct gn_rhythm *r, const uint8_t *frame, size_t len, int64_t now)
{
	uint64_t clock = 0;
	int64_t ahead;

	if (len != GN_CLOCK_SIZE || memcmp(frame, GN_CLOCK_MAGIC, 4) != 0) {
		return false;
	}
	for (unsigned i = 5; i < GN_CLOCK_SIZE; i++) {
		clock = clock << 8 | frame[i];
	}
	r->now = now;
	begin_again(r);
	if (!r->on || clock >= HIGHEST) {
		return true;
	}
	ahead = (int64_t)clock + ON_AIR - (now + r->offset);
	if (ahead < -WRONG) {
		tell(r, ANSWER, false);
		return true;
	}
	r->heard = now;
	if (ahead > 0) {
		follow(r, ahead);
	}
	if (ahead <= WRONG) {
		if (!r->must_tell) {
			r->tell_at = NEVER; /* it has just been said */
		}
		if (now >= opens(r)) {
			r->clock_out = true;
		}
	}
	if (frame[4]) {
		answer_call(r, frame[4]);
	}
	return true;
}

void gn_rhythm_stray(struct gn_rhythm *r, int64_t now)
{
	r->now = now;
	if (r->on && now >= r->settled && (now < opens(r) || now >= closes(r))) {
		tell(r, ANSWER, false);
	}
}

/* We have not called in this window, although we could. */
static bool may_call(const struct gn_rhythm *r)
{
	return r->now >= r->settled && r->now >= start(r) && r->now < start(r) + GN_OPEN && r->call < HOPS;
}

bool gn_rhythm_run(struct gn_rhythm *r, enum gn_demand waiting, uint8_t frame[GN_CLOCK_SIZE], int64_t now)
{
	bool say = false;

	r->allowance += now / ALLOWANCE_PART - r->now / ALLOWANCE_PART;
	r->allowance = r->allowance > ALLOWANCE ? ALLOWANCE : r->allowance;
	r->now = now;
	begin_again(r);
	if (now >= closes(r)) {
		plan(r);
	}
	if (r->on) {
		if (now >= r->search_at) {
			r->search_at = now + SEARCH + any(r, SEARCH / 10);
			stay_awake(r, GN_CYCLE + GUARD);
		}
		if (may_call(r) && now >= start(r) + (waiting == GN_URGENT ? 0 : LATE) && waiting) {
			r->call = HOPS;
			r->calls = CALLS;
			r->tell_at = now;
		}
		if (now >= r->tell_at) {
			r->tell_at = NEVER;
			r->must_tell = false;
			r->told_at = now;
			say = true;
		}
		for (unsigned i = 0; i < GN_FORMER; i++) {
			if (r->former[i].left && now >= r->former[i].at) {
				r->former[i].left--;
				r->former[i].at += GN_CYCLE;
				say = true;
			}
		}
		if (!r->clock_out && now >= start(r) + r->clock_in) {
			r->clock_out = true;
			say = say || now < start(r) + GN_OPEN;
		}
		if (say && r->calls && now >= start(r) && now < start(r) + GN_OPEN) {
			r->open_until = start(r) + GN_CYCLE + GN_OPEN;
			if (r->open_until + r->guard > r->awake_until) {
				r->awake_until = r->open_until + r->guard;
			}
			if (--r->calls) {
				tell(r, CALL_AGAIN, true);
			}
		}
	}
	r->awake = should_listen(r);
	if (say) {
		const uint64_t clock = (uint64_t)(now + r->offset);

		memcpy(frame, GN_CLOCK_MAGIC, 4);
		frame[4] = now >= start(r) && now < start(r) + GN_OPEN ? r->call : 0;
		for (unsigned i = 0; i < 8; i++) {
			frame[5 + i] = (uint8_t)(clock >> (56 - 8 * i));
		}
	}
	return say;
}

static int64_t earlier(int64_t a, int64_t b) { return a < b ? a : b; }
static int64_t later(int64_t a, int64_t b) { return a > b ? a : b; }

static int64_t may_send_at(const struct gn_rhythm *r)
{
	const int64_t at = r->on && r->now < r->open_until ? r->now : start(r) + r->send_in;

	return later(later(at, r->gap_until), r->on ? r->settled : at);
}

bool gn_rhythm_may_send(const struct gn_rhythm *r, int64_t now)
{
	return now >= may_send_at(r) && (now < start(r) + GN_OPEN || (r->on && now < r->open_until));
}

void gn_rhythm_sent(struct gn_rhythm *r, int64_t now)
{
	r->gap_until = now + 1 + any(r, GAP);
}

int64_t gn_rhythm_next(const struct gn_rhythm *r, enum gn_demand waiting)
{
	int64_t at = closes(r);

	if (waiting && (r->now < start(r) + GN_OPEN || (r->on && r->now < r->open_until))) {
		at = earlier(at, may_send_at(r));
	}
	if (!r->on) {
		return waiting ? at : NEVER;
	}
	at = earlier(at, earlier(r->search_at, r->tell_at));
	if (waiting && r->call < HOPS && r->now < start(r) + GN_OPEN) {
		at = earlier(at, later(r->settled, start(r) + (waiting == GN_URGENT ? 0 : LATE)));
	}
	for (unsigned i = 0; i < GN_FORMER; i++) {
		if (r->former[i].left) {
			at = earlier(at, r->former[i].at);
		}
	}
	if (!r->clock_out) {
		at = earlier(at, start(r) + r->clock_in);
	}
	if (!r->awake) {
		at = earlier(at, opens(r));
	} else if (r->awake_until > r->now) {
		at = earlier(at, r->awake_until);
	}
	return at;
}
