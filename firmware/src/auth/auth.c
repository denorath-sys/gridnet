/* SPDX-License-Identifier: GPL-3.0-only */
#include "auth.h"

#include <string.h>

#include "monocypher-ed25519.h"
#include "monocypher.h"

enum {
	USED = 0x01,
	HEARD = 0x02,  /* this hour */
	DIRTY = 0x04,  /* differs from what is in flash */
	STORED = 0x08, /* this peer is in flash, with a `highest` */
};

static const struct gn_addr everyone = {{0xFF, 0xFF, 0xFF, 0xFF}};

static bool same(struct gn_addr a, struct gn_addr b)
{
	return memcmp(a.b, b.b, GN_ADDR_SIZE) == 0;
}

static struct gn_peer *find(struct gn_auth *a, struct gn_addr addr)
{
	for (size_t i = 0; i < GN_MAX_PEERS; i++) {
		if ((a->peer[i].flags & USED) && same(a->peer[i].rec.addr, addr)) {
			return &a->peer[i];
		}
	}
	return NULL;
}

static uint8_t slot_of(const struct gn_auth *a, const struct gn_peer *p)
{
	return (uint8_t)(p - a->peer);
}

static bool acquainted(const struct gn_peer *p)
{
	return p->rec.hours >= GN_ACQUAINTED_AFTER;
}

static void store(struct gn_auth *a, struct gn_peer *p)
{
	p->flags = (uint8_t)((p->flags & ~DIRTY) | (p->rec.seen ? STORED : 0));
	a->cb.store_peer(a->cb.ctx, slot_of(a, p), &p->rec);
}

/* ---------------------------- delivered numbers --------------------------- */

static void raise_floor(struct gn_auth *a, struct gn_peer *p, uint32_t floor)
{
	const uint8_t slot = slot_of(a, p);

	if (floor <= p->rec.floor) {
		return;
	}
	p->rec.floor = floor;
	p->flags |= DIRTY;
	for (size_t i = 0; i < a->numbers;) {
		if (a->number_of[i] == slot && a->number[i] <= floor) {
			a->numbers--;
			a->number[i] = a->number[a->numbers];
			a->number_of[i] = a->number_of[a->numbers];
			p->messages--;
		} else {
			i++;
		}
	}
}

/* Of two peers, whose oldest number to give up? A stranger's before an
 * acquaintance's, then that of whoever has the most. */
static bool gives_up_before(const struct gn_peer *p, const struct gn_peer *q)
{
	const bool p_strange = !acquainted(p), q_strange = !acquainted(q);

	if (p_strange != q_strange) {
		return p_strange;
	}
	return p->messages != q->messages ? p->messages > q->messages : p->order < q->order;
}

/* Make room for `seq` from `p`. Forgetting a number would let its message be
 * replayed. Refusing everything from the same sender that is older does not. */
static void make_room(struct gn_auth *a, struct gn_peer *p, uint32_t seq)
{
	struct gn_peer *victim = p;
	uint32_t lowest;
	uint8_t slot;

	p->messages++; /* the new one counts */

	for (size_t i = 0; i < GN_MAX_PEERS; i++) {
		if (a->peer[i].messages && gives_up_before(&a->peer[i], victim)) {
			victim = &a->peer[i];
		}
	}
	p->messages--;
	slot = slot_of(a, victim);
	lowest = victim == p ? seq : UINT32_MAX;
	for (size_t i = 0; i < a->numbers; i++) {
		if (a->number_of[i] == slot && a->number[i] < lowest) {
			lowest = a->number[i];
		}
	}
	raise_floor(a, victim, lowest);
}

static bool was_delivered(const struct gn_auth *a, uint8_t slot, uint32_t seq)
{
	for (size_t i = 0; i < a->numbers; i++) {
		if (a->number[i] == seq && a->number_of[i] == slot) {
			return true;
		}
	}
	return false;
}

static void remember(struct gn_auth *a, struct gn_peer *p, uint32_t seq)
{
	const uint8_t slot = slot_of(a, p);

	if (a->numbers == GN_MAX_DELIVERED_NUMBERS) {
		make_room(a, p, seq);
		if (seq <= p->rec.floor) {
			return; /* covered by that */
		}
	}
	a->number[a->numbers] = seq;
	a->number_of[a->numbers++] = slot;
	p->messages++;
}

bool gn_auth_delivered(const struct gn_auth *a, uint8_t slot, size_t *at, uint32_t *seq)
{
	while (*at < a->numbers) {
		const size_t i = (*at)++;

		if (a->number_of[i] == slot) {
			*seq = a->number[i];
			return true;
		}
	}
	return false;
}

/* ---------------------------------- keys ---------------------------------- */

static void drop_conflict(struct gn_auth *a, struct gn_addr addr)
{
	for (size_t i = 0; i < a->conflicts; i++) {
		if (same(a->conflict[i].addr, addr)) {
			a->conflicts--;
			memmove(&a->conflict[i], &a->conflict[i + 1], (a->conflicts - i) * sizeof(a->conflict[0]));
			return;
		}
	}
}

static void note_conflict(struct gn_auth *a, const struct gn_peer *p, const uint8_t *offered)
{
	size_t i = 0;

	while (i < a->conflicts && !same(a->conflict[i].addr, p->rec.addr)) {
		i++;
	}
	if (i < a->conflicts && memcmp(a->conflict[i].key, offered, GN_KEY_SIZE) == 0) {
		return;
	}
	if (i == GN_MAX_CONFLICTS) {
		/* The oldest makes room: whoever is still there will be heard again. */
		drop_conflict(a, a->conflict[0].addr);
		i--;
	}
	if (i == a->conflicts) {
		a->conflicts++;
	}
	a->conflict[i].addr = p->rec.addr;
	memcpy(a->conflict[i].key, offered, GN_KEY_SIZE);
	a->cb.conflict(a->cb.ctx, p->rec.addr, p->rec.key, offered);
}

/* Give `p` a key, and forget what we knew of whoever had the slot. */
static void start_over(struct gn_auth *a, struct gn_peer *p, struct gn_addr addr, const uint8_t *key)
{
	const uint32_t order = p->order;

	if (p->flags & USED) {
		raise_floor(a, p, UINT32_MAX);
		drop_conflict(a, p->rec.addr);
	}
	memset(p, 0, sizeof(*p));
	p->order = order;
	p->rec.addr = addr;
	memcpy(p->rec.key, key, GN_KEY_SIZE);
	p->flags = USED | DIRTY;
}

/* A place for a key: a free one, or that of the stranger we have heard in the
 * fewest hours. Never an acquaintance's, because a forgotten address can be
 * taken over by whoever is heard under it next. */
static struct gn_peer *place_for_a_key(struct gn_auth *a)
{
	struct gn_peer *victim = NULL;

	for (size_t i = 0; i < GN_MAX_PEERS; i++) {
		struct gn_peer *p = &a->peer[i];

		if (!(p->flags & USED)) {
			return p;
		}
		if (!acquainted(p) && (!victim || p->rec.hours < victim->rec.hours ||
				       (p->rec.hours == victim->rec.hours && p->order < victim->order))) {
			victim = p;
		}
	}
	return victim;
}

static bool pin(struct gn_auth *a, struct gn_addr addr, const uint8_t *key)
{
	struct gn_peer *p = place_for_a_key(a);

	if (!p) {
		return false;
	}
	start_over(a, p, addr, key);
	p->order = a->next_order++;
	if (a->pins_left) {
		a->pins_left--;
		store(a, p);
	}
	return true;
}

bool gn_auth_accept(struct gn_auth *a, struct gn_addr addr, const uint8_t key[GN_KEY_SIZE])
{
	struct gn_peer *p = find(a, addr);
	uint8_t copy[GN_KEY_SIZE]; /* `key` may be the entry of a->conflict that goes */

	if (!p) {
		return false;
	}
	memcpy(copy, key, GN_KEY_SIZE);
	start_over(a, p, addr, copy);
	store(a, p);
	return true;
}

bool gn_auth_meet(struct gn_auth *a, struct gn_addr addr, const uint8_t key[GN_KEY_SIZE])
{
	struct gn_peer *p = find(a, addr);

	if (!p) {
		p = place_for_a_key(a);
		if (!p) {
			return false;
		}
		start_over(a, p, addr, key);
		p->order = a->next_order++;
	} else if (memcmp(p->rec.key, key, GN_KEY_SIZE) != 0) {
		start_over(a, p, addr, key);
	} else {
		drop_conflict(a, addr);
	}
	if (p->rec.hours < GN_ACQUAINTED_AFTER) {
		p->rec.hours = GN_ACQUAINTED_AFTER;
	}
	store(a, p);
	return true;
}

/* ------------------------------- signatures ------------------------------- */

void gn_auth_sign(void *auth, const struct gn_packet *pkt, uint8_t signature[GN_SIGNATURE_SIZE])
{
	struct gn_auth *a = auth;
	uint8_t content[GN_SIGNED_CONTENT_MAX];
	const int len = gn_packet_signed_content(pkt, content, sizeof(content));

	if (len < 0) {
		memset(signature, 0, GN_SIGNATURE_SIZE); /* nobody will take it */
		return;
	}
	crypto_ed25519_sign(signature, a->secret, content, (size_t)len);
}

static bool verify(const uint8_t *key, const struct gn_packet *pkt)
{
	uint8_t content[GN_SIGNED_CONTENT_MAX];
	const int len = gn_packet_signed_content(pkt, content, sizeof(content));

	return len >= 0 && crypto_ed25519_check(pkt->signature, key, content, (size_t)len) == 0;
}

/* ------------------------------- encryption ------------------------------- */

/* The key we share with the owner of `peer`, or NULL if theirs is one of the
 * few whose shared secret anybody can guess. */
static const uint8_t *pair_key(struct gn_auth *a, const uint8_t *peer)
{
	static const uint8_t version[] = "gridnet sealing v1", guessable[32];
	const uint8_t *ours = gn_auth_public_key(a);
	const bool ours_first = memcmp(ours, peer, GN_KEY_SIZE) < 0;
	struct gn_pair_key *entry;
	uint8_t shared[32], hash[64];
	crypto_sha512_ctx sha;

	for (size_t i = 0; i < GN_MAX_PAIR_KEYS; i++) {
		if (a->pair[i].state != GN_PAIR_FREE && memcmp(a->pair[i].peer, peer, GN_KEY_SIZE) == 0) {
			return a->pair[i].state == GN_PAIR_GOOD ? a->pair[i].key : NULL;
		}
	}
	entry = &a->pair[a->next_pair];
	a->next_pair = (uint8_t)((a->next_pair + 1) % GN_MAX_PAIR_KEYS);
	memcpy(entry->peer, peer, GN_KEY_SIZE);

	crypto_eddsa_to_x25519(hash, peer);
	crypto_x25519(shared, a->exchange, hash);
	entry->state = crypto_verify32(shared, guessable) == 0 ? GN_PAIR_REFUSED : GN_PAIR_GOOD;
	crypto_sha512_init(&sha);
	crypto_sha512_update(&sha, version, sizeof(version) - 1);
	crypto_sha512_update(&sha, shared, sizeof(shared));
	crypto_sha512_update(&sha, ours_first ? ours : peer, GN_KEY_SIZE);
	crypto_sha512_update(&sha, ours_first ? peer : ours, GN_KEY_SIZE);
	crypto_sha512_final(&sha, hash);
	memcpy(entry->key, hash, GN_KEY_SIZE);
	crypto_wipe(shared, sizeof(shared));
	crypto_wipe(hash, sizeof(hash));
	return entry->state == GN_PAIR_GOOD ? entry->key : NULL;
}

/* A node never uses a SEQ twice, reboots included, and SRC keeps the two
 * directions of one key apart, so neither does a nonce repeat. Whether there is
 * a signature is covered so that removing it does not go unnoticed. */
static void start_sealing(crypto_aead_ctx *aead, uint8_t covered[GN_ADDR_SIZE + 1], const uint8_t *key,
			  const struct gn_packet *pkt, bool is_signed)
{
	uint8_t nonce[12] = {0};

	memcpy(nonce, pkt->src.b, GN_ADDR_SIZE);
	for (int i = 0; i < 4; i++) {
		nonce[GN_ADDR_SIZE + i] = (uint8_t)(pkt->seq >> (24 - 8 * i));
	}
	crypto_aead_init_ietf(aead, key, nonce);
	memcpy(covered, pkt->dst.b, GN_ADDR_SIZE);
	covered[GN_ADDR_SIZE] = (uint8_t)(pkt->type | (is_signed ? 0x80 : 0));
}

bool gn_auth_seal(void *auth, const struct gn_packet *pkt, bool is_signed, uint8_t *out)
{
	struct gn_auth *a = auth;
	const struct gn_peer *p = find(a, pkt->dst);
	const uint8_t *key = p ? pair_key(a, p->rec.key) : NULL;
	uint8_t covered[GN_ADDR_SIZE + 1];
	crypto_aead_ctx aead;

	if (!key) {
		return false;
	}
	start_sealing(&aead, covered, key, pkt, is_signed);
	crypto_aead_write(&aead, out, out + pkt->payload_len, covered, sizeof(covered), pkt->payload,
			  pkt->payload_len);
	crypto_wipe(&aead, sizeof(aead));
	return true;
}

bool gn_auth_open(void *auth, const struct gn_packet *pkt, uint8_t *out)
{
	struct gn_auth *a = auth;
	const struct gn_peer *p = find(a, pkt->src);
	const uint8_t *key = p && pkt->payload_len >= GN_TAG_SIZE ? pair_key(a, p->rec.key) : NULL;
	uint8_t covered[GN_ADDR_SIZE + 1];
	crypto_aead_ctx aead;
	size_t len;
	int bad;

	if (!key) {
		return false;
	}
	len = (size_t)pkt->payload_len - GN_TAG_SIZE;
	start_sealing(&aead, covered, key, pkt, pkt->signature != NULL);
	bad = crypto_aead_read(&aead, out, pkt->payload + len, covered, sizeof(covered), pkt->payload, len);
	crypto_wipe(&aead, sizeof(aead));
	return !bad;
}

/* -------------------------------- verdicts -------------------------------- */

static bool is_sealed(const struct gn_packet *pkt)
{
	return pkt->type == GN_MSG || pkt->type == GN_APP_DATA ||
	       (pkt->type == GN_ACK && pkt->payload_len == 4 + GN_TAG_SIZE);
}

/* The key a packet brings along, or NULL. */
static const uint8_t *offered_key(const struct gn_packet *pkt)
{
	return (pkt->type == GN_IDENT || pkt->type == GN_BROADCAST) && pkt->payload_len >= GN_KEY_SIZE ? pkt->payload
												      : NULL;
}

static size_t peers(const struct gn_auth *a)
{
	size_t count = 0;

	for (size_t i = 0; i < GN_MAX_PEERS; i++) {
		count += a->peer[i].flags & USED;
	}
	return count;
}

enum gn_trust gn_auth_judge(void *auth, const struct gn_packet *pkt)
{
	struct gn_auth *a = auth;
	const struct gn_peer *p = find(a, pkt->src);
	const bool to_us = same(pkt->dst, a->address);
	const uint8_t *offered, *key;
	enum gn_trust refused;

	if (to_us && is_sealed(pkt)) {
		bool opens;

		if (!p) {
			return GN_TRUST_UNKNOWN;
		}
		opens = gn_auth_open(a, pkt, a->scratch);
		crypto_wipe(a->scratch, sizeof(a->scratch));
		if (!opens) {
			return GN_TRUST_DROP;
		}
		if (!pkt->signature) {
			return GN_TRUST_PINNED; /* nobody else could have sealed it */
		}
	}
	if (!pkt->signature) {
		switch (pkt->type) {
		case GN_ROUTE:
		case GN_BEACON:
		case GN_BROADCAST:
		case GN_IDENT:
			return GN_TRUST_DROP; /* without one, these are nothing */
		default:
			return GN_TRUST_UNSIGNED;
		}
	}
	offered = offered_key(pkt);
	key = offered ? offered : p ? p->rec.key : NULL;
	if (!key) {
		return pkt->type == GN_IDENT || pkt->type == GN_BROADCAST ? GN_TRUST_DROP : GN_TRUST_UNKNOWN;
	}
	/* Between two others it is not for us to say whose key is right: one of
	 * them may know better, and either can tell. Carry it as a stranger's. */
	refused = to_us || same(pkt->dst, everyone) ? GN_TRUST_DROP : GN_TRUST_UNKNOWN;
	if (!verify(key, pkt)) {
		return refused;
	}
	if (pkt->type == GN_BROADCAST && same(pkt->dst, everyone)) {
		refused = GN_TRUST_UNKNOWN; /* that goes for a call to everybody too, once we know that it has an author */
	}
	if (!p) {
		if (pkt->type == GN_BROADCAST && pkt->payload_len == GN_KEY_SIZE && peers(a) >= GN_MAX_PEERS_FOR_PRESENCE) {
			return refused;
		}
		return pin(a, pkt->src, key) ? GN_TRUST_FIRST_CONTACT : GN_TRUST_DROP;
	}
	if (memcmp(key, p->rec.key, GN_KEY_SIZE) != 0) {
		note_conflict(a, p, key);
		return refused;
	}
	return GN_TRUST_PINNED;
}

bool gn_auth_impersonates_us(void *auth, const struct gn_packet *pkt)
{
	struct gn_auth *a = auth;
	const uint8_t *key = offered_key(pkt);

	if (!key || !pkt->signature || memcmp(key, gn_auth_public_key(a), GN_KEY_SIZE) == 0 || !verify(key, pkt)) {
		return false;
	}
	a->cb.conflict(a->cb.ctx, a->address, gn_auth_public_key(a), key);
	return true;
}

const uint8_t *gn_auth_key(struct gn_auth *a, struct gn_addr addr)
{
	const struct gn_peer *p = find(a, addr);

	return p ? p->rec.key : NULL;
}

bool gn_auth_conflict(struct gn_auth *a, size_t index, struct gn_addr *addr, const uint8_t **known,
		      const uint8_t **offered)
{
	if (index >= a->conflicts) {
		return false;
	}
	*addr = a->conflict[index].addr;
	*known = gn_auth_key(a, *addr); /* it goes together with its conflict */
	*offered = a->conflict[index].key;
	return true;
}

bool gn_auth_has_conflict(void *auth, struct gn_addr addr)
{
	const struct gn_auth *a = auth;

	for (size_t i = 0; i < a->conflicts; i++) {
		if (same(a->conflict[i].addr, addr)) {
			return true;
		}
	}
	return false;
}

bool gn_auth_knows_key(void *auth, struct gn_addr addr)
{
	return find(auth, addr) != NULL;
}

bool gn_auth_is_acquaintance(void *auth, struct gn_addr addr)
{
	const struct gn_peer *p = find(auth, addr);

	return p && acquainted(p);
}

/* --------------------------------- replay --------------------------------- */
/* Only ever asked about packets that are proven to be from pkt->src: otherwise
 * one forged SEQ of 2^32-1 would silence a node for good. */

/* Move the window up by `by` numbers. */
static void shift(uint32_t *window, uint32_t by)
{
	const uint32_t words = by / 32, bits = by % 32;

	for (int i = GN_REPLAY_WINDOW / 32 - 1; i >= 0; i--) {
		const uint32_t from = (uint32_t)i - words;
		uint32_t w = 0;

		if ((uint32_t)i >= words) {
			w = window[from] << bits;
			if (bits && from > 0) {
				w |= window[from - 1] >> (32 - bits);
			}
		}
		window[i] = w;
	}
}

enum gn_freshness gn_auth_freshness(void *auth, const struct gn_packet *pkt)
{
	struct gn_peer *p = find(auth, pkt->src);

	if (!p) {
		return GN_OLD;
	}
	if (!p->rec.seen || pkt->seq > p->rec.highest) {
		shift(p->window, p->rec.seen ? pkt->seq - p->rec.highest : GN_REPLAY_WINDOW);
		p->window[0] |= 1;
		p->rec.seen = true;
		p->rec.highest = pkt->seq;
		p->flags |= DIRTY;
	} else {
		const uint32_t behind = p->rec.highest - pkt->seq;

		if (behind >= GN_REPLAY_WINDOW) {
			return GN_OLD;
		}
		if (p->window[behind / 32] >> (behind % 32) & 1) {
			return GN_DUPLICATE;
		}
		p->window[behind / 32] |= UINT32_C(1) << (behind % 32);
	}
	p->flags |= HEARD;
	return GN_NEW;
}

static bool may_take(const struct gn_auth *a, const struct gn_peer *p)
{
	return p && acquainted(p) ? p->taken < GN_MESSAGES_KNOWN : a->taken_by_strangers < GN_MESSAGES_STRANGERS;
}

static void take(struct gn_auth *a, struct gn_peer *p)
{
	if (p && acquainted(p)) {
		p->taken++;
	} else {
		a->taken_by_strangers++;
	}
}

bool gn_auth_take_broadcast(struct gn_auth *a, struct gn_addr addr)
{
	struct gn_peer *p = find(a, addr);

	if (!may_take(a, p)) {
		return false;
	}
	take(a, p);
	return true;
}

enum gn_freshness gn_auth_message_freshness(void *auth, const struct gn_packet *pkt)
{
	struct gn_auth *a = auth;
	struct gn_peer *p = find(a, pkt->src);

	if (!p || pkt->seq <= p->rec.floor) {
		return GN_OLD;
	}
	if (was_delivered(a, slot_of(a, p), pkt->seq)) {
		return GN_DUPLICATE;
	}
	return may_take(a, p) ? GN_NEW : GN_LATER;
}

void gn_auth_message_kept(void *auth, const struct gn_packet *pkt)
{
	struct gn_auth *a = auth;
	struct gn_peer *p = find(a, pkt->src);

	if (!p) {
		return;
	}
	take(a, p);
	remember(a, p, pkt->seq);
	/* Right away: a recording must not become news by a power cut. */
	if (p->flags & STORED) {
		a->cb.store_delivered(a->cb.ctx, slot_of(a, p), pkt->seq);
	} else {
		store(a, p);
	}
}

static uint16_t less(uint16_t taken, uint16_t by)
{
	return (uint16_t)(taken > by ? taken - by : 0);
}

void gn_auth_tick(struct gn_auth *a)
{
	const bool week = ++a->week_hours >= GN_MESSAGE_LIFETIME_H;

	if (week) {
		a->week_hours = 0;
	}
	a->pins_left = GN_PINS_STORED_AT_ONCE;
	a->taken_by_strangers = less(a->taken_by_strangers, GN_MESSAGES_STRANGERS_PER_HOUR);
	for (size_t i = 0; i < GN_MAX_PEERS; i++) {
		struct gn_peer *p = &a->peer[i];

		p->taken = less(p->taken, GN_MESSAGES_KNOWN_PER_HOUR);
		if ((p->flags & HEARD) && !acquainted(p)) {
			p->rec.hours++;
			p->flags |= DIRTY;
		}
		p->flags &= (uint8_t)~HEARD;
		if (week && p->rec.seen) {
			/* Anything numbered up to what we had already seen a
			 * full message lifetime ago cannot still be waiting to
			 * be sent. */
			raise_floor(a, p, p->rec.mark);
			p->rec.mark = p->rec.highest;
			p->flags |= DIRTY;
		}
		if ((p->flags & USED) && (p->flags & DIRTY)) {
			store(a, p);
		}
	}
	/* Last: if the power fails before, the week is an hour longer. */
	a->cb.store_week(a->cb.ctx, a->week_hours);
}

/* ---------------------------------- setup --------------------------------- */

void gn_auth_init(struct gn_auth *a, struct gn_addr address, const uint8_t seed[GN_SEED_SIZE],
		  const struct gn_auth_callbacks *cb)
{
	uint8_t copy[64];

	memset(a, 0, sizeof(*a));
	a->cb = *cb;
	a->address = address;
	a->pins_left = GN_PINS_STORED_AT_ONCE;
	crypto_sha512(copy, seed, GN_SEED_SIZE);
	memcpy(a->exchange, copy, sizeof(a->exchange));
	memcpy(copy, seed, GN_SEED_SIZE);
	crypto_ed25519_key_pair(a->secret, a->secret + 32, copy); /* wipes the seed it gets */
	crypto_wipe(copy, sizeof(copy));
}

const uint8_t *gn_auth_public_key(const struct gn_auth *a)
{
	return a->secret + 32;
}

void gn_auth_load_peer(struct gn_auth *a, uint8_t slot, const struct gn_peer_record *rec)
{
	struct gn_peer *p = &a->peer[slot];

	memset(p, 0, sizeof(*p));
	p->rec = *rec;
	p->order = a->next_order++;
	p->flags = USED;
	if (rec->seen) {
		p->flags |= STORED;
		memset(p->window, 0xFF, sizeof(p->window)); /* what we saw since is not known */
	}
}

void gn_auth_load_delivered(struct gn_auth *a, uint8_t slot, uint32_t seq)
{
	struct gn_peer *p = &a->peer[slot];

	if ((p->flags & USED) && seq > p->rec.floor && !was_delivered(a, slot, seq)) {
		remember(a, p, seq);
	}
}

void gn_auth_load_week(struct gn_auth *a, uint8_t hours)
{
	a->week_hours = hours;
}
