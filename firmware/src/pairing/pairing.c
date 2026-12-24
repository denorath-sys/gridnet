/* SPDX-License-Identifier: GPL-3.0-only */
#include "pairing.h"

#include <string.h>

#include "monocypher-ed25519.h"
#include "monocypher.h"

#define WINDOW (5 * 60000) /* after getting power */
#define CODE_LIFETIME (2 * 60000)
#define TRIES 5 /* per window */
#define REPEAT 1000
#define REPEATS 10
#define FLASH 300
#define BETWEEN_DIGITS 1500
#define BETWEEN_ROUNDS 4000

#define ID GN_PAIRING_ID_SIZE
#define NONCE GN_PAIRING_NONCE_SIZE
#define TAG GN_TAG_SIZE
#define HEAD 5 /* magic and kind */
#define CLAIM_SIZE (1 + GN_ADDR_SIZE + GN_KEY_SIZE)
#define GRANT_SIZE (GN_ADDR_SIZE + GN_KEY_SIZE + GN_WIFI_KEY_SIZE)

enum kind { SEEK = 1, HERE, ASK, SHOWING, TRY, ANSWER, CLAIM, GRANT };

/* In the order of `kind`. */
static const uint8_t length[] = {
	0,
	HEAD,
	HEAD + ID + 1,
	HEAD + ID + NONCE,
	HEAD + 2 * NONCE,
	HEAD + NONCE + 32,
	HEAD + NONCE + 32 + TAG,
	HEAD + NONCE + CLAIM_SIZE + TAG,
	HEAD + NONCE + GRANT_SIZE + TAG,
};

static const uint8_t version[] = "gridnet pairing v1";
#define VERSION_LEN (sizeof(version) - 1)

/* ---------------------------------- CPace --------------------------------- */

/* Each part goes in with its length in front. */
static void add(crypto_sha512_ctx *sha, const uint8_t *part, size_t len)
{
	const uint8_t l = (uint8_t)len;

	crypto_sha512_update(sha, &l, 1);
	crypto_sha512_update(sha, part, len);
}

/* The draft takes field elements of 255 bits, and crypto_elligator_map() ignores
 * the highest of them. It only ever uses the square, so the negative does as
 * well, and that one is short enough. (Not for the 19 values from 2^255 - 19 on.
 * No hash will ever be one.) */
static void shorten(uint8_t r[32])
{
	const uint8_t is_long = (uint8_t)(0 - (r[31] >> 6 & 1));
	unsigned borrow = 0;

	for (size_t i = 0; i < 32; i++) {
		const unsigned p = i == 0 ? 0xED : i == 31 ? 0x7F : 0xFF;
		const unsigned d = p - r[i] - borrow;

		borrow = d >> 8 & 1;
		r[i] = (uint8_t)((r[i] & ~is_long) | (d & is_long));
	}
}

void gn_cpace_generator(uint8_t g[32], const uint8_t *password, size_t password_len, const uint8_t *channel,
			size_t channel_len, const uint8_t *sid, size_t sid_len)
{
	static const uint8_t dsi[] = "CPace255", zeros[128];
	const size_t before = 1 + (1 + password_len) + sizeof(dsi);
	uint8_t hash[64];
	crypto_sha512_ctx sha;

	/* The password alone fills the first block of the hash, so that how long
	 * the rest takes says nothing about it. */
	crypto_sha512_init(&sha);
	add(&sha, dsi, sizeof(dsi) - 1);
	add(&sha, password, password_len);
	add(&sha, zeros, before < sizeof(zeros) ? sizeof(zeros) - before : 0);
	add(&sha, channel, channel_len);
	add(&sha, sid, sid_len);
	crypto_sha512_final(&sha, hash);
	hash[31] &= 0x7F;
	shorten(hash);
	crypto_elligator_map(g, hash);
	crypto_wipe(hash, sizeof(hash));
}

bool gn_cpace_key(uint8_t isk[64], const uint8_t *sid, size_t sid_len, const uint8_t secret[32],
		  const uint8_t theirs[32], const uint8_t ya[32], const uint8_t yb[32], const uint8_t *ad_a,
		  size_t ad_a_len, const uint8_t *ad_b, size_t ad_b_len)
{
	static const uint8_t dsi[] = "CPace255_ISK", guessable[32];
	uint8_t shared[32];
	crypto_sha512_ctx sha;
	bool good;

	crypto_x25519(shared, secret, theirs);
	good = crypto_verify32(shared, guessable) != 0;
	crypto_sha512_init(&sha);
	add(&sha, dsi, sizeof(dsi) - 1);
	add(&sha, sid, sid_len);
	add(&sha, shared, sizeof(shared));
	add(&sha, ya, 32);
	add(&sha, ad_a, ad_a_len);
	add(&sha, yb, 32);
	add(&sha, ad_b, ad_b_len);
	crypto_sha512_final(&sha, isk);
	crypto_wipe(shared, sizeof(shared));
	return good;
}

/* -------------------------- what both sides share ------------------------- */

void gn_pairing_wifi(const struct gn_pairing_link *link, char name[17], char passphrase[33])
{
	static const char upper[] = "0123456789ABCDEF", lower[] = "0123456789abcdef";
	uint8_t hash[64];

	crypto_sha512(hash, link->key, GN_KEY_SIZE);
	memcpy(name, "GRIDNET-", 8);
	for (size_t i = 0; i < 8; i++) {
		name[8 + i] = upper[hash[i / 2] >> (i % 2 ? 0 : 4) & 15];
	}
	name[16] = '\0';
	for (size_t i = 0; i < 32; i++) {
		passphrase[i] = lower[link->wifi[i / 2] >> (i % 2 ? 0 : 4) & 15];
	}
	passphrase[32] = '\0';
}

struct gn_addr gn_pairing_adapter_address(struct gn_addr terminal, uint8_t number)
{
	terminal.b[3] = (uint8_t)((terminal.b[3] + 32 * number) % 128 + 128);
	return terminal;
}

uint8_t gn_pairing_free_number(struct gn_addr terminal, const struct gn_pairing_link *links, size_t count)
{
	uint8_t oldest = 0;

	for (uint8_t n = 0; n < 4; n++) {
		const struct gn_addr a = gn_pairing_adapter_address(terminal, n);
		size_t i = 0;

		while (i < count && memcmp(links[i].address.b, a.b, GN_ADDR_SIZE) != 0) {
			i++;
		}
		if (i == count) {
			return n;
		}
		oldest = i ? oldest : n;
	}
	return oldest;
}

size_t gn_pairing_add_link(struct gn_pairing_link links[GN_MAX_LINKS], size_t count,
			   const struct gn_pairing_link *link)
{
	const struct gn_pairing_link copy = *link; /* it may be one of them */
	size_t gone = count < GN_MAX_LINKS ? count : 0;

	for (size_t i = 0; i < count; i++) {
		if (memcmp(links[i].key, copy.key, GN_KEY_SIZE) == 0) {
			gone = i;
		}
	}
	if (gone < count) {
		memmove(&links[gone], &links[gone + 1], (count - gone - 1) * sizeof(*links));
		count--;
	}
	links[count] = copy;
	return count + 1;
}

/* What kind of frame that is, or 0. */
static uint8_t kind_of(const uint8_t *frame, size_t len)
{
	const uint8_t kind = len >= HEAD && memcmp(frame, GN_PAIRING_MAGIC, 4) == 0 ? frame[4] : 0;

	return kind <= GRANT && len == length[kind] ? kind : 0;
}

/* Begin the frame to be sent. Returns where the rest goes. */
static uint8_t *begin(struct gn_pairing_session *s, enum kind kind)
{
	memcpy(s->frame, GN_PAIRING_MAGIC, 4);
	s->frame[4] = (uint8_t)kind;
	s->len = length[kind];
	return s->frame + HEAD;
}

static uint8_t *put(uint8_t *at, const void *data, size_t len)
{
	memcpy(at, data, len);
	return at + len;
}

static void forget(struct gn_pairing_session *s)
{
	crypto_wipe(s, sizeof(*s));
}

/* Each side seals at most one frame of each kind under its key, and the kind is
 * covered with everything else before the sealed part, which is at `at`. */
static void seal(struct gn_pairing_session *s, const uint8_t key[32], uint8_t number, size_t at)
{
	const uint8_t nonce[12] = {number};
	const size_t len = s->len - at - TAG;
	crypto_aead_ctx aead;

	crypto_aead_init_ietf(&aead, key, nonce);
	crypto_aead_write(&aead, s->frame + at, s->frame + at + len, s->frame, at, s->frame + at, len);
	crypto_wipe(&aead, sizeof(aead));
}

static bool open(uint8_t *out, const uint8_t key[32], uint8_t number, const uint8_t *frame, size_t at)
{
	const uint8_t nonce[12] = {number};
	const size_t len = length[frame[4]] - at - TAG;
	crypto_aead_ctx aead;
	int bad;

	crypto_aead_init_ietf(&aead, key, nonce);
	bad = crypto_aead_read(&aead, out, frame + at + len, frame, at, frame + at, len);
	crypto_wipe(&aead, sizeof(aead));
	return !bad;
}

/* Our half of CPace: s->secret has been drawn. */
static void make_point(const struct gn_pairing_session *s, const uint8_t code[GN_PAIRING_CODE_LENGTH],
		       uint8_t point[32])
{
	uint8_t channel[VERSION_LEN + ID], generator[32];

	memcpy(channel, version, VERSION_LEN);
	memcpy(channel + VERSION_LEN, s->id, ID);
	gn_cpace_generator(generator, code, GN_PAIRING_CODE_LENGTH, channel, sizeof(channel), s->nonce,
			   sizeof(s->nonce));
	crypto_x25519(point, s->secret, generator);
	crypto_wipe(generator, sizeof(generator));
}

/* The other half: s->seal. */
static bool make_keys(struct gn_pairing_session *s, const uint8_t *theirs, const uint8_t *ya, const uint8_t *yb)
{
	uint8_t isk[64], both[64];
	crypto_sha512_ctx sha;
	const bool good =
		gn_cpace_key(isk, s->nonce, sizeof(s->nonce), s->secret, theirs, ya, yb, version, 0, version, 0);

	crypto_sha512_init(&sha);
	crypto_sha512_update(&sha, version, VERSION_LEN);
	crypto_sha512_update(&sha, isk, sizeof(isk));
	crypto_sha512_final(&sha, both);
	memcpy(s->seal[0], both, 32);
	memcpy(s->seal[1], both + 32, 32);
	crypto_wipe(isk, sizeof(isk));
	crypto_wipe(both, sizeof(both));
	crypto_wipe(s->secret, sizeof(s->secret));
	return good;
}

/* ------------------------------- the Adapter ------------------------------ */

void gn_adapter_init(struct gn_adapter *a, const uint8_t key[GN_KEY_SIZE], const struct gn_pairing_link *own,
		     const struct gn_adapter_callbacks *cb, int64_t now)
{
	memset(a, 0, sizeof(*a));
	a->cb = *cb;
	a->owned = own != NULL;
	if (own) {
		a->own = *own;
	}
	memcpy(a->own.key, key, GN_KEY_SIZE);
	a->cb.random(a->cb.ctx, a->id, ID);
	a->tries = TRIES;
	a->closes_at = now + WINDOW;
}

static bool is_open(const struct gn_adapter *a, int64_t now)
{
	return now < a->closes_at && a->tries > 0;
}

static void end(struct gn_adapter *a)
{
	forget(&a->s);
	crypto_wipe(a->code, sizeof(a->code));
}

static void expire(struct gn_adapter *a, int64_t now)
{
	if (a->s.waits_for && now - a->shown_at >= CODE_LIFETIME) {
		end(a);
	}
}

static void send_frame(struct gn_adapter *a)
{
	a->cb.send(a->cb.ctx, a->s.frame, a->s.len);
}

enum gn_light gn_adapter_light(struct gn_adapter *a, int64_t now)
{
	int32_t round = BETWEEN_ROUNDS, at;

	expire(a, now);
	if (a->s.waits_for != TRY) {
		return GN_LIGHT_FREE;
	}
	for (size_t i = 0; i < GN_PAIRING_CODE_LENGTH; i++) {
		round += 2 * FLASH * a->code[i] + BETWEEN_DIGITS;
	}
	at = (int32_t)(now - a->shown_at) % round;
	for (size_t i = 0; i < GN_PAIRING_CODE_LENGTH && at >= 0; i++) {
		if (at < 2 * FLASH * a->code[i]) {
			return at / FLASH % 2 ? GN_LIGHT_OFF : GN_LIGHT_ON;
		}
		at -= 2 * FLASH * a->code[i] + BETWEEN_DIGITS;
	}
	return GN_LIGHT_OFF;
}

static void on_seek(struct gn_adapter *a)
{
	uint8_t frame[HEAD + ID + 1] = GN_PAIRING_MAGIC;

	frame[4] = HERE;
	*put(frame + HEAD, a->id, ID) = a->owned;
	a->cb.send(a->cb.ctx, frame, sizeof(frame));
}

/* Somebody else asking gets a new code too: it might be the same person, after
 * a restart. */
static void on_ask(struct gn_adapter *a, const uint8_t *nonce, int64_t now)
{
	struct gn_pairing_session *s = &a->s;

	if (!s->waits_for || memcmp(s->nonce, nonce, NONCE) != 0) {
		if (!is_open(a, now)) {
			return;
		}
		end(a);
		for (size_t i = 0; i < GN_PAIRING_CODE_LENGTH;) {
			uint8_t byte;

			a->cb.random(a->cb.ctx, &byte, 1);
			if (byte < 252) {
				a->code[i++] = (uint8_t)(1 + byte % 6);
			}
		}
		memcpy(s->id, a->id, ID);
		memcpy(s->nonce, nonce, NONCE);
		a->cb.random(a->cb.ctx, s->nonce + NONCE, NONCE);
		put(begin(s, SHOWING), s->nonce, 2 * NONCE);
		s->waits_for = TRY;
		a->shown_at = now;
	}
	if (s->waits_for == TRY) {
		send_frame(a);
	}
}

static void on_try(struct gn_adapter *a, const uint8_t *theirs)
{
	struct gn_pairing_session *s = &a->s;

	if (s->waits_for == TRY) {
		uint8_t ours[32];

		/* One guess for each code, right or wrong: we do not learn which
		 * until the Terminal answers, and it need not. */
		a->tries--;
		a->cb.random(a->cb.ctx, s->secret, sizeof(s->secret));
		memcpy(s->point, theirs, 32);
		make_point(s, a->code, ours);
		if (!make_keys(s, theirs, theirs, ours)) {
			end(a);
			return;
		}
		s->waits_for = CLAIM;
		put(put(begin(s, ANSWER), s->nonce + NONCE, NONCE), ours, 32);
		seal(s, s->seal[1], 0, HEAD + NONCE + 32);
	} else if (s->waits_for != CLAIM || memcmp(theirs, s->point, 32) != 0) {
		return;
	}
	send_frame(a);
}

static void on_claim(struct gn_adapter *a, const uint8_t *frame)
{
	struct gn_pairing_session *s = &a->s;

	if (s->waits_for == CLAIM) {
		struct gn_pairing_link own = a->own;
		uint8_t claim[CLAIM_SIZE];
		struct gn_addr terminal;
		uint8_t *at;

		if (!open(claim, s->seal[0], 0, frame, HEAD + NONCE)) {
			return;
		}
		memcpy(terminal.b, claim + 1, GN_ADDR_SIZE);
		if (!a->owned || claim[0] & 1) {
			/* Whoever knew the old Wi-Fi key is out. */
			own.address = gn_pairing_adapter_address(terminal, claim[0] >> 1 & 3);
			a->cb.random(a->cb.ctx, own.wifi, GN_WIFI_KEY_SIZE);
		}
		if (!a->cb.keep(a->cb.ctx, &own, terminal, claim + 1 + GN_ADDR_SIZE)) {
			return; /* it will ask again */
		}
		a->own = own;
		a->owned = true;
		a->tries++;
		s->waits_for = GRANT;
		at = put(begin(s, GRANT), s->nonce + NONCE, NONCE);
		put(put(put(at, own.address.b, GN_ADDR_SIZE), own.key, GN_KEY_SIZE), own.wifi, GN_WIFI_KEY_SIZE);
		seal(s, s->seal[1], 1, HEAD + NONCE);
		crypto_wipe(&own, sizeof(own));
	}
	if (s->waits_for == GRANT) {
		send_frame(a);
	}
}

void gn_adapter_receive(struct gn_adapter *a, const uint8_t *frame, size_t len, int64_t now)
{
	const uint8_t kind = kind_of(frame, len);
	const uint8_t *body = frame + HEAD;

	expire(a, now);
	if (kind == SEEK) {
		if (is_open(a, now)) {
			on_seek(a);
		}
	} else if (kind == ASK) {
		if (memcmp(body, a->id, ID) == 0) {
			on_ask(a, body + ID, now);
		}
	} else if ((kind == TRY || kind == CLAIM) && a->s.waits_for && memcmp(body, a->s.nonce + NONCE, NONCE) == 0) {
		if (kind == TRY) {
			on_try(a, body + NONCE);
		} else {
			on_claim(a, frame);
		}
	}
}

/* ------------------------------ the Terminal ------------------------------ */

void gn_terminal_init(struct gn_terminal *t, struct gn_addr address, const uint8_t key[GN_KEY_SIZE],
		      const struct gn_terminal_callbacks *cb)
{
	memset(t, 0, sizeof(*t));
	t->cb = *cb;
	t->address = address;
	memcpy(t->key, key, GN_KEY_SIZE);
	t->send_at = INT64_MAX;
}

void gn_terminal_stop(struct gn_terminal *t)
{
	forget(&t->s);
	t->send_at = INT64_MAX;
}

/* Send what is in the frame until there is an answer. */
static void say(struct gn_terminal *t, enum kind wait_for, int64_t now)
{
	t->s.waits_for = (uint8_t)wait_for;
	t->send_at = now;
	t->left = REPEATS;
	gn_terminal_run(t, now);
}

static void finish(struct gn_terminal *t, enum gn_pairing_result result, const struct gn_pairing_link *link)
{
	gn_terminal_stop(t);
	t->cb.result(t->cb.ctx, result, link);
}

void gn_terminal_seek(struct gn_terminal *t, int64_t now)
{
	gn_terminal_stop(t);
	begin(&t->s, SEEK);
	say(t, HERE, now);
}

void gn_terminal_choose(struct gn_terminal *t, const uint8_t id[GN_PAIRING_ID_SIZE], bool take_over, uint8_t number,
			int64_t now)
{
	uint8_t chosen[ID]; /* `id` may be in what we wipe */

	memcpy(chosen, id, ID);
	gn_terminal_stop(t);
	t->take_over = take_over;
	t->number = number;
	memcpy(t->s.id, chosen, ID);
	t->cb.random(t->cb.ctx, t->s.nonce, NONCE);
	put(put(begin(&t->s, ASK), chosen, ID), t->s.nonce, NONCE);
	say(t, SHOWING, now);
}

bool gn_terminal_enter(struct gn_terminal *t, const char *code, int64_t now)
{
	struct gn_pairing_session *s = &t->s;
	uint8_t digits[GN_PAIRING_CODE_LENGTH];

	if (s->waits_for != TRY) {
		return false;
	}
	for (size_t i = 0; i < sizeof(digits); i++) {
		if (code[i] < '1' || code[i] > '6') {
			return false;
		}
		digits[i] = (uint8_t)(code[i] - '0');
	}
	if (code[sizeof(digits)] != '\0') {
		return false;
	}
	t->cb.random(t->cb.ctx, s->secret, sizeof(s->secret));
	make_point(s, digits, s->point);
	crypto_wipe(digits, sizeof(digits));
	put(put(begin(s, TRY), s->nonce + NONCE, NONCE), s->point, 32);
	say(t, ANSWER, now);
	return true;
}

int64_t gn_terminal_next(const struct gn_terminal *t)
{
	return t->send_at;
}

void gn_terminal_run(struct gn_terminal *t, int64_t now)
{
	if (now < t->send_at) {
		return;
	}
	if (t->left == 0) {
		finish(t, GN_NO_ANSWER, NULL);
		return;
	}
	if (t->s.waits_for != HERE) { /* looking around has no end */
		t->left--;
	}
	t->send_at = now + REPEAT;
	t->cb.send(t->cb.ctx, t->s.frame, t->s.len);
}

static void on_answer(struct gn_terminal *t, const uint8_t *frame, int64_t now)
{
	struct gn_pairing_session *s = &t->s;
	const uint8_t *theirs = frame + HEAD + NONCE;
	uint8_t nothing[1], *at;

	if (!make_keys(s, theirs, s->point, theirs) || !open(nothing, s->seal[1], 0, frame, HEAD + NONCE + 32)) {
		/* Never wait for a better one: each is a guess at the code by
		 * whoever sent it. */
		finish(t, GN_WRONG_CODE, NULL);
		return;
	}
	at = put(begin(s, CLAIM), s->nonce + NONCE, NONCE);
	*at++ = (uint8_t)(t->take_over | t->number << 1);
	put(put(at, t->address.b, GN_ADDR_SIZE), t->key, GN_KEY_SIZE);
	seal(s, s->seal[0], 0, HEAD + NONCE);
	say(t, GRANT, now);
}

void gn_terminal_receive(struct gn_terminal *t, const uint8_t *frame, size_t len, int64_t now)
{
	struct gn_pairing_session *s = &t->s;
	const uint8_t kind = kind_of(frame, len);
	const uint8_t *body = frame + HEAD;

	if (kind == 0 || kind != s->waits_for) {
		return;
	}
	if (kind == HERE) {
		t->cb.found(t->cb.ctx, body, body[ID] != 0);
	} else if (kind == SHOWING) {
		if (memcmp(body, s->nonce, NONCE) == 0) {
			memcpy(s->nonce + NONCE, body + NONCE, NONCE);
			s->waits_for = TRY;
			t->send_at = INT64_MAX;
			t->cb.result(t->cb.ctx, GN_CODE_WANTED, NULL);
		}
	} else if (memcmp(body, s->nonce + NONCE, NONCE) != 0) {
		return;
	} else if (kind == ANSWER) {
		on_answer(t, frame, now);
	} else if (kind == GRANT) {
		uint8_t grant[GRANT_SIZE];
		struct gn_pairing_link link;

		if (open(grant, s->seal[1], 1, frame, HEAD + NONCE)) {
			memcpy(link.address.b, grant, GN_ADDR_SIZE);
			memcpy(link.key, grant + GN_ADDR_SIZE, GN_KEY_SIZE);
			memcpy(link.wifi, grant + GN_ADDR_SIZE + GN_KEY_SIZE, GN_WIFI_KEY_SIZE);
			finish(t, GN_PAIRED, &link);
			crypto_wipe(&link, sizeof(link));
			crypto_wipe(grant, sizeof(grant));
		}
	}
}
