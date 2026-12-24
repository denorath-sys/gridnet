/* SPDX-License-Identifier: GPL-3.0-only */
/* Damaged packets and more peers and messages than fit, for the authenticator,
 * under the sanitizers, with its invariants checked along the way. Real keys
 * for a few, since signatures take most of the time. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "auth.h"

#define PEOPLE 4

enum { USED = 0x01 }; /* as in auth.c */

static uint32_t state = 1;
static uint32_t sum; /* of all verdicts and signatures; the same on every machine */
static struct gn_auth *us, *them[PEOPLE];
static struct gn_peer_record flash[GN_MAX_PEERS];
static uint8_t in_flash[GN_MAX_PEERS];
static struct {
	uint32_t seq;
	uint8_t slot;
} numbers[8192];
static size_t stored;
static unsigned conflicts;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

static void add(uint32_t x)
{
	sum = (sum ^ x) * 16777619u;
}

static void on_store_delivered(void *ctx, uint8_t slot, uint32_t seq)
{
	(void)ctx;
	assert(in_flash[slot] && stored < sizeof(numbers) / sizeof(numbers[0]));
	numbers[stored].slot = slot;
	numbers[stored++].seq = seq;
}

static void on_store_peer(void *ctx, uint8_t slot, const struct gn_peer_record *rec)
{
	size_t at = 0, kept = 0;
	uint32_t seq;

	if (ctx != us) {
		return;
	}
	for (size_t i = 0; i < stored; i++) {
		if (numbers[i].slot != slot) {
			numbers[kept++] = numbers[i];
		}
	}
	stored = kept;
	flash[slot] = *rec;
	in_flash[slot] = 1;
	while (gn_auth_delivered(us, slot, &at, &seq)) {
		assert(seq > rec->floor);
		on_store_delivered(ctx, slot, seq);
	}
}

static void on_store_week(void *ctx, uint8_t hours)
{
	(void)ctx;
	assert(hours < GN_MESSAGE_LIFETIME_H);
}

static void on_conflict(void *ctx, struct gn_addr addr, const uint8_t *known, const uint8_t *offered)
{
	(void)ctx;
	(void)addr;
	assert(memcmp(known, offered, GN_KEY_SIZE) != 0);
	conflicts++;
}

static void check(void)
{
	size_t total = 0;

	for (size_t i = 0; i < GN_MAX_PEERS; i++) {
		const struct gn_peer *p = &us->peer[i];
		size_t at = 0, count = 0;
		uint32_t seq;

		while (gn_auth_delivered(us, (uint8_t)i, &at, &seq)) {
			assert((p->flags & USED) && seq > p->rec.floor);
			count++;
		}
		assert(count == p->messages && p->rec.hours <= GN_ACQUAINTED_AFTER);
		total += count;
	}
	assert(total == us->numbers && us->numbers <= GN_MAX_DELIVERED_NUMBERS && us->conflicts <= GN_MAX_CONFLICTS);
}

static void reboot(const struct gn_auth_callbacks *cb)
{
	const uint8_t seed[GN_SEED_SIZE] = {42};
	static const struct gn_addr address = {{1, 1, 1, 1}};
	const uint8_t week = us->week_hours;

	gn_auth_init(us, address, seed, cb);
	for (size_t i = 0; i < GN_MAX_PEERS; i++) {
		if (in_flash[i]) {
			gn_auth_load_peer(us, (uint8_t)i, &flash[i]);
		}
	}
	for (size_t i = 0; i < stored; i++) {
		gn_auth_load_delivered(us, numbers[i].slot, numbers[i].seq);
	}
	gn_auth_load_week(us, week);
	check();
}

static void message(const struct gn_packet *pkt)
{
	const enum gn_freshness fresh = gn_auth_message_freshness(us, pkt);

	add(fresh);
	if (fresh == GN_NEW) {
		gn_auth_message_kept(us, pkt);
	}
}

/* What a node asks about a packet, which is in a buffer of exactly its size. */
static void receive(const uint8_t *data, size_t len)
{
	uint8_t *exact = malloc(len), *text;
	struct gn_packet pkt;
	enum gn_trust trust;

	assert(exact);
	memcpy(exact, data, len);
	if (gn_packet_decode(&pkt, exact, len) == 0) {
		add(gn_auth_impersonates_us(us, &pkt));
		trust = gn_auth_judge(us, &pkt);
		add(trust);
		if (trust >= GN_TRUST_FIRST_CONTACT) {
			add(gn_auth_freshness(us, &pkt));
			message(&pkt);
		}
		text = malloc(pkt.payload_len >= GN_TAG_SIZE ? pkt.payload_len - GN_TAG_SIZE + 1u : 1u);
		assert(text);
		add(gn_auth_open(us, &pkt, text));
		free(text);
		add(gn_auth_has_conflict(us, pkt.src));
	}
	free(exact);
}

static void send(struct gn_auth *from, struct gn_addr to)
{
	static const uint8_t types[] = {1, 1, 1, 1, 2, 3, 4, 5, 5, 6, 7, 0x10, 0x11};
	uint8_t payload[GN_PAYLOAD_MAX], signature[GN_SIGNATURE_SIZE], out[GN_PACKET_MAX];
	const bool is_signed = rnd(2);
	struct gn_packet pkt = {0};
	int len;

	pkt.src = rnd(20) ? from->address : us->address;
	pkt.dst = to;
	pkt.seq = 1 + rnd(3000);
	pkt.type = types[rnd(sizeof(types))];
	pkt.payload = payload;
	pkt.payload_len = pkt.type == GN_ACK ? 4 : (uint8_t)rnd(GN_SIGNED_PAYLOAD_MAX - GN_TAG_SIZE + 1);
	memset(payload, 9, sizeof(payload));
	if ((pkt.type == GN_IDENT || pkt.type == GN_BROADCAST) && pkt.payload_len >= GN_KEY_SIZE) {
		memcpy(payload, gn_auth_public_key(from), GN_KEY_SIZE);
	}
	if ((pkt.type == GN_MSG || pkt.type == GN_ACK || pkt.type == GN_APP_DATA) &&
	    gn_auth_seal(from, &pkt, is_signed, payload)) {
		pkt.payload_len = (uint8_t)(pkt.payload_len + GN_TAG_SIZE);
	}
	if (is_signed) {
		gn_auth_sign(from, &pkt, signature);
		add(signature[rnd(64)]);
		pkt.signature = signature;
	}
	if (rnd(10) == 0) {
		payload[rnd(sizeof(payload))] ^= 1;
	}
	len = gn_packet_encode(&pkt, out, sizeof(out));
	assert(len > 0);
	receive(out, (size_t)len);
	if (rnd(3) == 0) {
		receive(out, (size_t)len);
	}
}

/* Peers without a real key, to fill the tables. */
static void crowd(uint32_t step)
{
	const struct gn_addr addr = {{2, (uint8_t)(rnd(300) / 256), (uint8_t)rnd(40), 7}};
	struct gn_packet pkt = {0};

	pkt.src = addr;
	pkt.seq = 1 + step + rnd(500);
	if (!gn_auth_knows_key(us, addr)) {
		struct gn_peer_record rec = {0};
		const uint8_t slot = (uint8_t)rnd(GN_MAX_PEERS);

		if (us->peer[slot].flags & USED) {
			return;
		}
		rec.addr = addr;
		memset(rec.key, (int)rnd(256), sizeof(rec.key));
		gn_auth_load_peer(us, slot, &rec);
		on_store_peer(us, slot, &rec);
	}
	add(gn_auth_freshness(us, &pkt));
	message(&pkt);
}

int main(void)
{
	struct gn_auth_callbacks cb = {NULL, on_store_peer, on_store_delivered, on_store_week, on_conflict};
	uint8_t seed[GN_SEED_SIZE] = {0};

	us = calloc(1, sizeof(*us));
	assert(us);
	cb.ctx = us;
	reboot(&cb);
	cb.ctx = NULL;
	for (uint8_t i = 0; i < PEOPLE; i++) {
		struct gn_peer_record rec = {0};

		them[i] = malloc(sizeof(*them[i]));
		assert(them[i]);
		seed[0] = i;
		/* The last claims the address of the one before. */
		gn_auth_init(them[i], (struct gn_addr){{1, 1, 1, (uint8_t)(i == PEOPLE - 1 ? i + 1 : i + 2)}}, seed, &cb);
		rec.addr = us->address;
		memcpy(rec.key, gn_auth_public_key(us), GN_KEY_SIZE);
		gn_auth_load_peer(them[i], 0, &rec);
	}
	cb.ctx = us;
	for (uint32_t step = 0; step < 6000; step++) {
		static const struct gn_addr all = {{0xFF, 0xFF, 0xFF, 0xFF}};

		crowd(step);
		if (rnd(6) == 0) {
			send(them[rnd(PEOPLE)], rnd(3) ? us->address : rnd(2) ? all : them[0]->address);
		}
		if (rnd(60) == 0) {
			gn_auth_tick(us);
		}
		if (rnd(100) == 0 && us->conflicts) {
			assert(gn_auth_accept(us, us->conflict[0].addr, us->conflict[0].key));
		}
		if (rnd(400) == 0) {
			reboot(&cb);
		}
		if (step % 16 == 0) {
			check();
		}
	}
	assert(conflicts > 10);
	for (int i = 0; i < PEOPLE; i++) {
		free(them[i]);
	}
	free(us);
	printf("stress_auth: ok %08x\n", (unsigned)sum);
	return 0;
}
