/* SPDX-License-Identifier: GPL-3.0-only */
#include "screen.h"

#include <string.h>

/* The longest an answer takes is some 30 ms of cryptography, two frames of 22 ms
 * and erasing flash. Asking too early does no harm. */
#define REPEAT_AFTER 500 /* ms */
#define SILENT_AFTER 6   /* tries */

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static struct gn_addr get_addr(const uint8_t *p)
{
	return (struct gn_addr){{p[0], p[1], p[2], p[3]}};
}

/* ---------------------------------- asking -------------------------------- */

static void transmit(struct gn_screen *s, int64_t now)
{
	uint8_t hello[3 + 2] = {GN_HELLO, 0, GN_WIRE_VERSION};

	s->again_at = now + REPEAT_AFTER;
	if (s->greeted) {
		gn_wire_send(s->request, s->len, s->cb.write, s->cb.ctx);
	} else {
		gn_wire_send(hello, 3, s->cb.write, s->cb.ctx);
	}
}

/* Say who we are again; what we asked comes after that. */
static void greet(struct gn_screen *s, int64_t now)
{
	s->greeted = false;
	transmit(s, now);
}

void gn_screen_init(struct gn_screen *s, const struct gn_screen_callbacks *cb, int64_t now)
{
	memset(s, 0, sizeof(*s));
	s->cb = *cb;
	greet(s, now);
}

void gn_screen_run(struct gn_screen *s, int64_t now)
{
	if (now < gn_screen_next(s)) {
		return;
	}
	if (s->tries < SILENT_AFTER) {
		s->tries++;
	}
	transmit(s, now);
	if (s->tries == SILENT_AFTER && !s->silent) {
		s->silent = true;
		s->cb.silent(s->cb.ctx, true);
	}
}

int64_t gn_screen_next(const struct gn_screen *s)
{
	return s->busy || !s->greeted ? s->again_at : INT64_MAX;
}

bool gn_screen_busy(const struct gn_screen *s)
{
	return s->busy;
}

static bool begin(struct gn_screen *s, enum gn_wire_kind kind)
{
	if (s->busy) {
		return false;
	}
	s->number = s->number == 255 ? 1 : (uint8_t)(s->number + 1);
	s->request[0] = (uint8_t)kind;
	s->request[1] = s->number;
	s->len = 2;
	return true;
}

static void put(struct gn_screen *s, const void *data, size_t len)
{
	if (len) {
		memcpy(s->request + s->len, data, len);
		s->len = (uint8_t)(s->len + len);
	}
}

static void put32(struct gn_screen *s, uint32_t x)
{
	const uint8_t bytes[4] = {(uint8_t)(x >> 24), (uint8_t)(x >> 16), (uint8_t)(x >> 8), (uint8_t)x};

	put(s, bytes, 4);
}

static bool go(struct gn_screen *s, int64_t now)
{
	s->busy = true;
	if (s->greeted) {
		s->tries = 0;
		transmit(s, now);
	}
	return true;
}

bool gn_screen_ask(struct gn_screen *s, enum gn_wire_kind kind, int64_t now)
{
	return begin(s, kind) && go(s, now);
}

static bool ask32(struct gn_screen *s, enum gn_wire_kind kind, uint32_t x, int64_t now)
{
	if (!begin(s, kind)) {
		return false;
	}
	put32(s, x);
	return go(s, now);
}

static bool ask_about(struct gn_screen *s, enum gn_wire_kind kind, const void *what, size_t len, int64_t now)
{
	if (len > GN_WIRE_MAX - 2 || !begin(s, kind)) {
		return false;
	}
	put(s, what, len);
	return go(s, now);
}

bool gn_screen_fetch(struct gn_screen *s, uint32_t after, int64_t now)
{
	return ask32(s, GN_NEXT, after, now);
}

bool gn_screen_remove(struct gn_screen *s, uint32_t id, int64_t now)
{
	return ask32(s, GN_REMOVE, id, now);
}

bool gn_screen_send(struct gn_screen *s, uint32_t after, struct gn_addr dst, enum gn_type type, bool is_signed,
		    const uint8_t *text, size_t len, int64_t now)
{
	const uint8_t how[2] = {(uint8_t)type, is_signed};

	if (len > GN_WIRE_MAX - 12 || !begin(s, GN_SEND)) {
		return false;
	}
	put32(s, after);
	put(s, dst.b, GN_ADDR_SIZE);
	put(s, how, 2);
	put(s, text, len);
	return go(s, now);
}

bool gn_screen_broadcast(struct gn_screen *s, const uint8_t *text, size_t len, int64_t now)
{
	return ask_about(s, GN_CALL_ALL, text, len, now);
}

bool gn_screen_told(struct gn_screen *s, uint32_t seq, int64_t now)
{
	return ask32(s, GN_TOLD, seq, now);
}

bool gn_screen_peer(struct gn_screen *s, struct gn_addr addr, int64_t now)
{
	return ask_about(s, GN_PEER, addr.b, GN_ADDR_SIZE, now);
}

bool gn_screen_conflict(struct gn_screen *s, uint8_t index, int64_t now)
{
	return ask_about(s, GN_CONFLICT, &index, 1, now);
}

bool gn_screen_accept(struct gn_screen *s, struct gn_addr addr, const uint8_t key[GN_KEY_SIZE], int64_t now)
{
	if (!begin(s, GN_ACCEPT)) {
		return false;
	}
	put(s, addr.b, GN_ADDR_SIZE);
	put(s, key, GN_KEY_SIZE);
	return go(s, now);
}

bool gn_screen_set_address(struct gn_screen *s, struct gn_addr addr, int64_t now)
{
	return ask_about(s, GN_SET_ADDRESS, addr.b, GN_ADDR_SIZE, now);
}

bool gn_screen_choose(struct gn_screen *s, const uint8_t id[8], bool take_over, int64_t now)
{
	const uint8_t how = take_over;

	if (!begin(s, GN_PAIR_CHOOSE)) {
		return false;
	}
	put(s, id, 8);
	put(s, &how, 1);
	return go(s, now);
}

bool gn_screen_choose_keys(struct gn_screen *s, const uint8_t id[8], int64_t now)
{
	return ask_about(s, GN_KEYS_CHOOSE, id, 8, now);
}

bool gn_screen_enter(struct gn_screen *s, const char code[4], int64_t now)
{
	return ask_about(s, GN_PAIR_ENTER, code, 4, now);
}

/* --------------------------------- answers -------------------------------- */

/* What the answer holds. False if it is not what it should be. */
static bool read(struct gn_reply *r, const uint8_t *p, size_t len)
{
	switch (r->kind) {
	case GN_STATUS:
		if (len != 13) {
			return false;
		}
		r->is.status.address = get_addr(p);
		for (int i = 0; i < 3; i++) {
			r->is.status.iface[i].state = p[4 + 2 * i];
			r->is.status.iface[i].neighbours = p[5 + 2 * i];
		}
		r->is.status.waiting = p[10];
		r->is.status.mail = p[11];
		r->is.status.adapters = p[12];
		return true;
	case GN_NEXT:
		if (len < 17) {
			return false;
		}
		r->is.mail.id = get32(p);
		r->is.mail.src = get_addr(p + 4);
		r->is.mail.seq = get32(p + 8);
		r->is.mail.type = p[12];
		r->is.mail.trust = (enum gn_trust)p[13];
		r->is.mail.known = p[14];
		r->is.mail.hours = (uint16_t)(p[15] << 8 | p[16]);
		r->is.mail.text = p + 17;
		r->is.mail.len = (uint8_t)(len - 17);
		return true;
	case GN_SEND:
		if (len != 4) {
			return false;
		}
		r->is.seq = get32(p);
		return true;
	case GN_OUTCOME:
		if (len != 5) {
			return false;
		}
		r->is.outcome.seq = get32(p);
		r->is.outcome.acknowledged = p[4];
		return true;
	case GN_PEER:
		if (len != 4 && len != 4 + GN_FINGERPRINT_SIZE) {
			return false;
		}
		r->is.peer.cost = p[0];
		r->is.peer.iface = p[1];
		r->is.peer.acquaintance = p[2];
		r->is.peer.conflict = p[3];
		r->is.peer.fingerprint = len > 4 ? p + 4 : NULL;
		return true;
	case GN_CONFLICT:
		if (len != GN_ADDR_SIZE + 2 * GN_FINGERPRINT_SIZE + GN_KEY_SIZE) {
			return false;
		}
		r->is.conflict.addr = get_addr(p);
		r->is.conflict.known = p + GN_ADDR_SIZE;
		r->is.conflict.offered = p + GN_ADDR_SIZE + GN_FINGERPRINT_SIZE;
		r->is.conflict.key = p + GN_ADDR_SIZE + 2 * GN_FINGERPRINT_SIZE;
		return true;
	case GN_PAIR_STATE:
		if (len % 10 != 1 || len > 1 + 10 * GN_SCREEN_FOUND) {
			return false;
		}
		r->is.pairing.step = (enum gn_pairing_step)p[0];
		r->is.pairing.count = (uint8_t)(len / 10);
		for (size_t i = 0; i < len / 10; i++) {
			r->is.pairing.found[i].id = p + 1 + 10 * i;
			r->is.pairing.found[i].owned = p[9 + 10 * i];
			r->is.pairing.found[i].strength = (int8_t)p[10 + 10 * i];
		}
		return true;
	case GN_KEYS_STATE:
		if (len % 10 != 5 || len > 5 + 10 * GN_SCREEN_FOUND) {
			return false;
		}
		r->is.keys.step = (enum gn_keys_step)p[0];
		r->is.keys.code = get32(p + 1);
		r->is.keys.count = (uint8_t)(len / 10);
		for (size_t i = 0; i < len / 10; i++) {
			r->is.keys.found[i].id = p + 5 + 10 * i;
			r->is.keys.found[i].strength = (int8_t)p[14 + 10 * i];
		}
		return true;
	default:
		return len == 0;
	}
}

static void answered(struct gn_screen *s, const uint8_t *frame, size_t len, int64_t now)
{
	struct gn_reply r;

	if (frame[0] == (GN_HELLO | GN_ANSWER)) {
		if (s->greeted || len < 4) {
			return;
		}
		if (frame[3] != GN_WIRE_VERSION) {
			s->cb.mismatch(s->cb.ctx, frame[3]);
			return; /* and ask again: it may be updated */
		}
		s->greeted = true;
		if (s->busy) {
			transmit(s, now);
		}
		return;
	}
	if (!s->greeted || !s->busy || frame[0] != (s->request[0] | GN_ANSWER) || frame[1] != s->number) {
		return;
	}
	if (frame[2] == GN_WHO) {
		greet(s, now);
		return;
	}
	memset(&r, 0, sizeof(r));
	r.kind = (enum gn_wire_kind)s->request[0];
	r.status = (enum gn_wire_status)frame[2];
	if (r.status == GN_OK && !read(&r, frame + 3, len - 3)) {
		r.status = GN_BAD;
	}
	s->busy = false;
	s->cb.reply(s->cb.ctx, &r);
}

void gn_screen_push(struct gn_screen *s, uint8_t byte, int64_t now)
{
	const size_t len = gn_line_push(&s->line, byte);
	const uint8_t *frame = s->line.buf;

	if (!len) {
		return;
	}
	s->tries = 0;
	if (s->silent) {
		s->silent = false;
		s->cb.silent(s->cb.ctx, false);
	}
	if (frame[0] == GN_NEWS && len == 3) {
		if (!s->greeted) {
			return; /* everything is new after the greeting */
		}
		if (frame[2] & GN_NEWS_RESTARTED) {
			greet(s, now);
		} else {
			s->cb.news(s->cb.ctx, frame[2]);
		}
	} else if (frame[0] == GN_LIVE && len >= 8) {
		s->cb.live(s->cb.ctx, get_addr(frame + 2), frame[6], (enum gn_trust)frame[7], frame + 8, len - 8);
	} else if (frame[0] == GN_KEY && len == 5) {
		s->cb.key(s->cb.ctx, (uint32_t)(frame[2] << 8 | frame[3]), frame[4]);
	} else if ((frame[0] & GN_ANSWER) && len >= 3) {
		answered(s, frame, len, now);
	}
}
