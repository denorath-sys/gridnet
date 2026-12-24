/* SPDX-License-Identifier: GPL-3.0-only */
/* Random packets, messages and answers from the crypto side for the node,
 * under the sanitizers, with its invariants checked along the way. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "node.h"

static uint32_t state = 1;
static uint32_t range;
static struct gn_node *n;
static struct gn_message stored[GN_MAX_OUTBOX]; /* free if len is 255 */
static uint32_t last_seq, reserved_seq;
static bool owed, asked; /* store_seq() failed; was called */
static bool is_new, kept, may_acknowledge; /* the last message to us */
static unsigned sent, delivered, settled, repeated, full;
static struct gn_claim claims[8];
static uint32_t sum; /* of all that was sent; the same on every machine */

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

static struct gn_addr some_address(void)
{
	const uint32_t a = rnd(range);

	return (struct gn_addr){{1, 1, (uint8_t)(a >> 8), (uint8_t)a}};
}

static struct gn_message *find_stored(uint32_t seq)
{
	for (size_t i = 0; i < GN_MAX_OUTBOX; i++) {
		if (stored[i].len != 255 && stored[i].seq == seq) {
			return &stored[i];
		}
	}
	return NULL;
}

static void on_transmit(void *ctx, enum gn_interface iface, const uint8_t *data, size_t len, struct gn_claim claim)
{
	uint8_t copy[GN_PACKET_MAX];
	struct gn_packet pkt;

	(void)ctx;
	assert(len <= sizeof(copy) && (n->up >> iface & 1));
	memcpy(copy, data, len);
	for (size_t i = 0; i < len; i++) {
		sum = (sum ^ data[i]) * 16777619u;
	}
	assert(gn_packet_decode(&pkt, copy, len) == 0);
	assert(pkt.relayed == (memcmp(pkt.src.b, n->cfg.address.b, 4) != 0));
	if (!pkt.relayed) {
		assert(pkt.seq < reserved_seq); /* or it would be used again after a reboot */
		assert(pkt.type != GN_ACK || may_acknowledge);
		assert(pkt.type == GN_MSG || pkt.type == GN_APP_DATA || pkt.type >= GN_GAME_STATE || pkt.seq >= last_seq);
		last_seq = pkt.seq > last_seq ? pkt.seq : last_seq;
	}
	repeated += pkt.relayed;
	claims[sent++ % 8] = claim;
}

static uint32_t on_airtime(void *ctx, enum gn_interface iface, size_t len)
{
	(void)ctx;
	return (uint32_t)len * (iface == GN_PLC ? 3333 : 32);
}

static uint32_t on_random(void *ctx, uint32_t max)
{
	(void)ctx;
	return rnd(4) ? rnd(max + 1) : rnd(2) * max;
}

static enum gn_trust on_judge(void *ctx, const struct gn_packet *pkt)
{
	const enum gn_trust trust = (enum gn_trust)rnd(5);

	(void)ctx;
	if (!pkt->signature && pkt->type != GN_MSG && pkt->type != GN_APP_DATA && pkt->type != GN_ACK) {
		return GN_TRUST_UNSIGNED;
	}
	/* What is sealed for us is from whom it says, or from nobody. */
	return trust == GN_TRUST_UNSIGNED && memcmp(pkt->dst.b, n->cfg.address.b, 4) == 0 ? GN_TRUST_PINNED : trust;
}

static enum gn_freshness on_freshness(void *ctx, const struct gn_packet *pkt)
{
	(void)ctx;
	(void)pkt;
	return rnd(4) ? GN_NEW : (enum gn_freshness)rnd(3);
}

static enum gn_freshness on_message_freshness(void *ctx, const struct gn_packet *pkt)
{
	const enum gn_freshness fresh = rnd(2) ? GN_NEW : (enum gn_freshness)rnd(4);

	(void)ctx;
	(void)pkt;
	is_new = fresh == GN_NEW;
	may_acknowledge = fresh == GN_DUPLICATE;
	return fresh;
}

static bool on_packet_question(void *ctx, const struct gn_packet *pkt)
{
	(void)ctx;
	(void)pkt;
	return rnd(2);
}

static bool on_address_question(void *ctx, struct gn_addr addr)
{
	(void)ctx;
	return (addr.b[3] + rnd(8) / 7) % 3 == 0;
}

static void on_sign(void *ctx, const struct gn_packet *pkt, uint8_t signature[GN_SIGNATURE_SIZE])
{
	(void)ctx;
	assert(pkt->payload_len <= GN_SIGNED_PAYLOAD_MAX);
	memset(signature, (int)rnd(256), GN_SIGNATURE_SIZE);
}

static bool on_seal(void *ctx, const struct gn_packet *pkt, bool is_signed, uint8_t *out)
{
	(void)ctx;
	assert(pkt->payload_len + GN_TAG_SIZE <= (is_signed ? GN_SIGNED_PAYLOAD_MAX : GN_PAYLOAD_MAX));
	memmove(out, pkt->payload, pkt->payload_len);
	memset(out + pkt->payload_len, 7, GN_TAG_SIZE);
	return rnd(4);
}

static bool on_open(void *ctx, const struct gn_packet *pkt, uint8_t *out)
{
	(void)ctx;
	if (pkt->payload_len < GN_TAG_SIZE) {
		return false;
	}
	memmove(out, pkt->payload, (size_t)(pkt->payload_len - GN_TAG_SIZE));
	return rnd(4);
}

static bool on_store(void *ctx, const struct gn_message *msg, const uint8_t *text)
{
	(void)ctx;
	(void)text;
	assert(msg->seq < reserved_seq);
	for (size_t i = 0; i < GN_MAX_OUTBOX; i++) {
		if (stored[i].len == 255) {
			stored[i] = *msg;
			return true;
		}
	}
	assert(!"more messages than fit");
	return false;
}

static bool on_load(void *ctx, uint32_t seq, uint8_t *text)
{
	const struct gn_message *msg = find_stored(seq);

	(void)ctx;
	assert(msg);
	memset(text, 1, msg->len);
	return rnd(500) != 0;
}

static void on_store_age(void *ctx, uint32_t seq, uint32_t age)
{
	(void)ctx;
	assert(find_stored(seq) && age <= 7 * 24 * 3600 + 90000); /* run() can be a step late */
	find_stored(seq)->age = age;
}

static bool on_store_seq(void *ctx, uint32_t seq)
{
	(void)ctx;
	owed = rnd(20) == 0;
	asked = true;
	if (owed) {
		return false;
	}
	assert(seq > last_seq && seq > reserved_seq);
	reserved_seq = seq;
	return true;
}

static void on_store_introduced(void *ctx)
{
	(void)ctx;
}

static void on_message_kept(void *ctx, const struct gn_packet *pkt)
{
	(void)ctx;
	(void)pkt;
	assert(kept);
	may_acknowledge = true;
}

static bool on_deliver(void *ctx, const struct gn_packet *pkt, enum gn_trust trust)
{
	uint32_t total = 0;

	(void)ctx;
	assert(trust != GN_TRUST_DROP && trust != GN_TRUST_UNKNOWN);
	for (size_t i = 0; i < pkt->payload_len; i++) {
		total += pkt->payload[i];
	}
	delivered += total != 1;
	kept = rnd(8);
	if (pkt->type == GN_MSG || pkt->type == GN_APP_DATA) {
		assert(is_new);
		is_new = false;
	}
	return kept;
}

static void on_settled(void *ctx, uint32_t seq, bool acknowledged)
{
	(void)ctx;
	assert(find_stored(seq));
	find_stored(seq)->len = 255;
	settled += acknowledged;
}

static uint32_t some_seq(void)
{
	const uint32_t s = rnd(GN_MAX_OUTBOX);

	return stored[s].len != 255 && rnd(2) ? stored[s].seq : rnd(3000);
}

static struct gn_addr some_target(void)
{
	static const struct gn_addr all = {{0xFF, 0xFF, 0xFF, 0xFF}};
	const uint32_t pick = rnd(10);

	return pick < 5 ? n->cfg.address : pick < 7 ? all : some_address();
}

/* In a buffer of exactly its size, so that reading past it is noticed. */
static void receive(int64_t now)
{
	static const uint8_t types[] = {1, 1, 1, 2, 2, 2, 3, 4, 5, 6, 7, 0x10, 0x11, 0x12, 0x20};
	uint8_t payload[GN_PAYLOAD_MAX], signature[GN_SIGNATURE_SIZE] = {(uint8_t)rnd(256)}, out[GN_PACKET_MAX];
	const bool is_signed = rnd(2);
	const enum gn_interface iface = n->attached & 2 ? (enum gn_interface)rnd(GN_INTERFACES) : GN_PLC;
	struct gn_packet pkt = {0};
	uint8_t *exact;
	int len;

	for (size_t i = 0; i < sizeof(payload); i++) {
		payload[i] = (uint8_t)rnd(256);
	}
	pkt.src = rnd(30) ? some_address() : n->cfg.address;
	pkt.dst = some_target();
	pkt.next = some_target();
	pkt.seq = rnd(3000);
	pkt.type = types[rnd(sizeof(types))];
	pkt.relayed = rnd(3) == 0;
	pkt.payload = payload;
	pkt.payload_len = (uint8_t)rnd(is_signed ? GN_SIGNED_PAYLOAD_MAX + 1 : GN_PAYLOAD_MAX + 1);
	if (is_signed) {
		pkt.signature = signature;
	}
	if (pkt.type == GN_ACK) {
		const uint32_t seq = some_seq();
		const struct gn_message *msg = find_stored(seq);

		payload[0] = (uint8_t)(seq >> 24);
		payload[1] = (uint8_t)(seq >> 16);
		payload[2] = (uint8_t)(seq >> 8);
		payload[3] = (uint8_t)seq;
		pkt.payload_len = rnd(3) ? 4 + GN_TAG_SIZE : (uint8_t)rnd(30);
		pkt.dst = n->cfg.address;
		if (msg && rnd(4)) {
			pkt.src = msg->dst;
		}
	}
	len = gn_packet_encode(&pkt, out, sizeof(out));
	if (len <= 0) {
		return;
	}
	for (uint32_t copies = 1 + rnd(3); copies; copies--) {
		const size_t size = rnd(20) ? (size_t)len : rnd((uint32_t)len + 1);

		exact = malloc(size ? size : 1);
		assert(exact);
		memcpy(exact, out, size);
		if (size && rnd(20) == 0) {
			exact[rnd((uint32_t)size)] ^= (uint8_t)(1 << rnd(8));
		}
		gn_node_receive(n, iface, exact, size, now);
		free(exact);
	}
}

static void check(void)
{
	size_t waiting = 0;

	for (size_t i = 0; i < GN_MAX_OUTBOX; i++) {
		waiting += stored[i].len != 255;
	}
	assert(waiting == n->outbox_count);
	assert(n->held_count <= GN_MAX_HELD);
	for (size_t k = 0; k < n->held_count; k++) {
		size_t theirs = 0;

		for (size_t j = 0; j < n->held_count; j++) {
			theirs += memcmp(n->held[j].src.b, n->held[k].src.b, 4) == 0;
		}
		assert(theirs <= GN_HELD_PER_SOURCE);
	}
}

static void one_round(int round)
{
	struct gn_node_config cfg = {
		.introduced = round % 2,
		.cb = {NULL, on_transmit, on_airtime, on_random, on_judge, on_packet_question, on_address_question,
		       on_freshness, on_message_freshness, on_message_kept, on_address_question, on_address_question,
		       on_sign, on_seal, on_open,
		       on_store, on_load, on_store_age, on_store_seq, on_store_introduced, on_deliver, on_settled},
	};
	int64_t now = round % 3 ? rnd(1000000) : INT64_C(1) << 33; /* four months */

	range = round % 2 ? 6 : 400;
	cfg.address = some_address();
	memset(claims, 0, sizeof(claims));
	if (round % 5 != 1) {
		for (size_t i = 0; i < GN_MAX_OUTBOX; i++) {
			stored[i].len = 255;
		}
		last_seq = 0;
		reserved_seq = 1;
		owed = false;
	}
	cfg.seq = reserved_seq;
	gn_node_init(n, &cfg, now);
	gn_node_attach(n, GN_PLC, 4, now);
	if (round % 4) {
		gn_node_attach(n, GN_MESH, 1, now);
		gn_node_attach(n, GN_LINK, 1, now);
	}
	for (size_t i = 0; i < GN_MAX_OUTBOX; i++) {
		if (stored[i].len != 255) { /* a reboot */
			assert(gn_node_resume(n, &stored[i], now));
		}
	}
	for (int step = 0; step < 4000; step++) {
		uint8_t text[GN_TEXT_MAX + 1];
		uint32_t seq;

		gn_node_run(n, now);
		assert(gn_node_next(n) > now);
		receive(now);
		memset(text, 2, sizeof(text));
		if (rnd(6) == 0) {
			static const enum gn_type types[] = {GN_MSG, GN_MSG, GN_APP_DATA, GN_GAME_STATE, GN_BEACON};

			full += gn_node_send(n, some_target(), types[rnd(5)], text, rnd(sizeof(text) + 1), rnd(2), &seq,
					     now) == GN_ERR_OUTBOX_FULL;
		}
		if (rnd(100) == 0) {
			gn_node_switch(n, (enum gn_interface)rnd(GN_INTERFACES), rnd(3), now);
		}
		if (rnd(200) == 0) {
			gn_node_leave(n, (enum gn_interface)rnd(GN_INTERFACES), now);
		}
		if (rnd(40) == 0) {
			const bool was_owed = owed;

			asked = false;
			if (gn_node_broadcast(n, text, rnd(GN_BROADCAST_TEXT_MAX + 2), now) == 0) {
				assert(asked || !was_owed); /* not silent for good */
			}
		}
		for (int i = 0; i < 8; i++) {
			(void)gn_node_still_wanted(n, (enum gn_interface)(i % GN_INTERFACES), claims[i], now);
		}
		check();
		now += rnd(20) ? rnd(3000) : rnd(round % 5 ? 1500000 : 90000000);
	}
}

/* Every allowance of an acquaintance is its own. */
static void separate_accounts(void)
{
	static struct gn_quotas q;
	const struct gn_addr friend = {{1, 2, 3, 4}};

	for (int i = 0; i < GN_INTERFACES; i++) {
		assert(gn_quota_acquaintance(&q, friend, (enum gn_interface)i, true, 3000000, 1000));
		assert(!gn_quota_acquaintance(&q, friend, (enum gn_interface)i, true, 100000, 1000));
	}
	for (int i = 0; i < GN_INTERFACES; i++) {
		assert(gn_quota_acquaintance(&q, friend, (enum gn_interface)i, false, 10000000, 1000));
	}
}

int main(void)
{
	separate_accounts();
	n = malloc(sizeof(*n));
	assert(n);
	for (int round = 0; round < 30; round++) {
		one_round(round);
	}
	assert(sent > 10000 && delivered > 1000 && settled > 100 && repeated > 1000 && full > 10);
	free(n);
	printf("stress_node: ok %08x\n", (unsigned)sum);
	return 0;
}
