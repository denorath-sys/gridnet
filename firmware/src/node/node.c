/* SPDX-License-Identifier: GPL-3.0-only */
#include "node.h"

#include <string.h>

#define SECONDS(s) ((int64_t)(s) * 1000)

#define DEDUP_WINDOW SECONDS(15)
#define RETRY_INTERVAL SECONDS(30)
#define RETRY_MAX SECONDS(960)
/* Getting around a dead path can take four attempts: routed and flooded, each
 * once until the message arrives and once until its ACK does. */
#define QUICK_RETRIES 4
#define WAKE_WINDOW SECONDS(5)
#define OUTBOX_EXPIRY SECONDS(7 * 24 * 3600)
#define SAVE_INTERVAL SECONDS(3600)
#define SAVE_FIRST SECONDS(60) /* after a reboot */
/* By a reboot, on average. Without it, messages never expire if the power never lasts an hour. */
#define AGE_LOST (SAVE_INTERVAL / 2)
#define SEQ_RESERVE 1000

#define FLOOD_WINDOW 500
#define BROADCAST_WINDOW SECONDS(5)
#define BROADCAST_COPIES 3

#define ASK_DELAY SECONDS(2) /* random, so that one of many who need the same key asks */
#define ASK_RETRY SECONDS(15)
#define ASK_ATTEMPTS 3
#define IDENT_MIN_INTERVAL SECONDS(5)
#define COMPARE_INTERVAL SECONDS(600)
#define HOLD_TIME SECONDS(60)

enum { ACTED_ON = 0x01, BROADCAST = 0x02, ON_AIR = 0x04 /* and 0x08 */ };

static const struct gn_addr everyone = {{0xFF, 0xFF, 0xFF, 0xFF}};

/* ------------------------------ small things ------------------------------ */

static bool same(struct gn_addr a, struct gn_addr b)
{
	return memcmp(a.b, b.b, GN_ADDR_SIZE) == 0;
}

static bool is_sealed_type(uint8_t type)
{
	return type == GN_MSG || type == GN_APP_DATA;
}

static uint32_t draw(struct gn_node *n, int64_t max)
{
	return n->cfg.cb.random(n->cfg.cb.ctx, (uint32_t)max);
}

static bool on(const struct gn_node *n, int i)
{
	return n->up >> i & 1;
}

/* Where to put or find an entry of a ring with `size` places. */
static size_t ring_add(struct gn_ring *ring, size_t size)
{
	const size_t at = ring->next;

	ring->next = (uint8_t)((at + 1) % size);
	if (ring->count < size) {
		ring->count++;
	}
	return at;
}

static struct gn_noted *noted(struct gn_notes *notes, struct gn_addr addr)
{
	for (size_t i = 0; i < notes->ring.count; i++) {
		if (same(notes->note[i].addr, addr)) {
			return &notes->note[i];
		}
	}
	return NULL;
}

static void note(struct gn_notes *notes, struct gn_addr addr, int64_t now)
{
	struct gn_noted *entry = noted(notes, addr);

	if (!entry) {
		entry = &notes->note[ring_add(&notes->ring, GN_MAX_NOTED)];
		entry->addr = addr;
	}
	entry->at = (uint32_t)now;
}

static bool noted_within(struct gn_notes *notes, struct gn_addr addr, int64_t interval, int64_t now)
{
	const struct gn_noted *entry = noted(notes, addr);

	return entry && (uint32_t)now - entry->at < (uint32_t)interval;
}

/* ------------------------- packets seen lately ---------------------------- */

/* What a packet is recognised by, whoever repeats it. Includes the contents:
 * going by SRC and SEQ alone, anyone could send junk under a number the real
 * sender is about to use, and have the real packet dropped. */
static uint64_t name_of(const struct gn_node *n, const struct gn_packet *pkt)
{
	const uint8_t rest[] = {(uint8_t)(pkt->seq >> 24), (uint8_t)(pkt->seq >> 16), (uint8_t)(pkt->seq >> 8),
				(uint8_t)pkt->seq,         pkt->type,                 pkt->payload_len};
	struct gn_siphash h;

	gn_siphash_init(&h, n->cfg.hash_key);
	gn_siphash_add(&h, pkt->src.b, GN_ADDR_SIZE);
	gn_siphash_add(&h, pkt->dst.b, GN_ADDR_SIZE);
	gn_siphash_add(&h, rest, sizeof(rest));
	gn_siphash_add(&h, pkt->payload, pkt->payload_len);
	if (pkt->signature) {
		gn_siphash_add(&h, pkt->signature, GN_SIGNATURE_SIZE);
	}
	return gn_siphash_end(&h);
}

static const struct gn_recent *find_recent(const struct gn_node *n, uint64_t name)
{
	for (size_t i = 0; i < n->recent_ring.count; i++) {
		if (n->recent[i].name == name) {
			return &n->recent[i];
		}
	}
	return NULL;
}

static struct gn_recent *recall(struct gn_node *n, uint64_t name)
{
	struct gn_recent *r = (struct gn_recent *)find_recent(n, name);

	if (!r) {
		r = &n->recent[ring_add(&n->recent_ring, GN_MAX_RECENT)];
		memset(r, 0, sizeof(*r));
		r->name = name;
	}
	return r;
}

static void was_on_air(struct gn_recent *r, int i, int64_t now)
{
	r->flags |= (uint8_t)(ON_AIR << i);
	r->on_air[i] = (uint32_t)now;
}

bool gn_node_still_wanted(const struct gn_node *n, enum gn_interface iface, struct gn_claim claim, int64_t now)
{
	const struct gn_recent *r = claim.until == GN_ALWAYS_WANTED ? NULL : find_recent(n, claim.name);

	if (!r) {
		return true;
	}
	if (claim.until == GN_UNLESS_COPIED) {
		return r->equal_copies[iface] < BROADCAST_COPIES;
	}
	return !(r->flags & (ON_AIR << iface)) || (uint32_t)now - r->on_air[iface] >= DEDUP_WINDOW;
}

/* ------------------------------ transmitting ------------------------------ */

/* Our own packets are put together in n->tx: first the payload here, then the
 * signature behind it, then the rest around them. */
static uint8_t *payload_of(struct gn_node *n)
{
	return n->tx + GN_HEADER_SIZE;
}

static uint32_t next_seq(struct gn_node *n)
{
	const uint32_t seq = n->seq++;

	if (n->seq > n->seq_reserved) {
		const uint32_t reserve = n->seq + SEQ_RESERVE;

		n->muted = !n->cfg.cb.store_seq(n->cfg.cb.ctx, reserve);
		if (!n->muted) {
			n->seq_reserved = reserve;
		}
	}
	return seq;
}

static struct gn_packet our_packet(struct gn_node *n, uint8_t type, struct gn_addr dst, uint8_t payload_len)
{
	struct gn_packet pkt = {0};

	pkt.src = n->cfg.address;
	pkt.dst = dst;
	pkt.next = everyone;
	pkt.seq = next_seq(n);
	pkt.type = type;
	pkt.payload = payload_of(n);
	pkt.payload_len = payload_len;
	return pkt;
}

static void sign(struct gn_node *n, struct gn_packet *pkt)
{
	uint8_t *signature = payload_of(n) + pkt->payload_len;

	n->cfg.cb.sign(n->cfg.cb.ctx, pkt, signature);
	pkt->signature = signature;
}

static bool seal(struct gn_node *n, struct gn_packet *pkt, bool is_signed)
{
	if (!n->cfg.cb.seal(n->cfg.cb.ctx, pkt, is_signed, payload_of(n))) {
		return false;
	}
	pkt->payload_len = (uint8_t)(pkt->payload_len + GN_TAG_SIZE);
	if (is_signed) {
		sign(n, pkt);
	}
	return true;
}

static void put_on(struct gn_node *n, int i, struct gn_packet *pkt, struct gn_addr next, int64_t now)
{
	const struct gn_claim claim = {GN_ALWAYS_WANTED, 0};
	int len;

	if (n->muted || !on(n, i)) {
		return;
	}
	was_on_air(recall(n, name_of(n, pkt)), i, now);
	if (pkt->signature) {
		gn_router_transmitted(&n->router, (enum gn_interface)i, now);
	}
	pkt->next = next;
	len = gn_packet_encode(pkt, n->tx, sizeof(n->tx));
	if (len > 0) {
		n->cfg.cb.transmit(n->cfg.cb.ctx, (enum gn_interface)i, n->tx, (size_t)len, claim);
	}
}

static void flood(struct gn_node *n, struct gn_packet *pkt, int64_t now)
{
	for (int i = 0; i < GN_INTERFACES; i++) {
		if (on(n, i)) {
			put_on(n, i, pkt, everyone, now);
		}
	}
}

/* By the cheapest known path, whichever interface that is on. False if there is
 * none, and then nothing was sent. */
static bool send_routed(struct gn_node *n, struct gn_packet *pkt, struct gn_path *path, int64_t now)
{
	if (!gn_router_path(&n->router, pkt->dst, now, path)) {
		return false;
	}
	put_on(n, path->iface, pkt, path->next_hop, now);
	return true;
}

/* ------------------------------ learning keys ----------------------------- */

static void send_our_key(struct gn_node *n, int i, struct gn_packet *pkt, int64_t now)
{
	struct gn_path path;

	memcpy(payload_of(n), n->cfg.public_key, GN_KEY_SIZE);
	sign(n, pkt);
	if (same(pkt->dst, everyone)) {
		put_on(n, i, pkt, everyone, now);
	} else if (!send_routed(n, pkt, &path, now)) {
		flood(n, pkt, now);
		gn_router_query(&n->router, pkt->dst, now); /* they will ask again; know the way by then */
	}
}

/* Our key, to everyone in earshot. */
static void introduce(struct gn_node *n, int i, int64_t now)
{
	struct gn_packet pkt;

	if (now - n->ident_at[i] < IDENT_MIN_INTERVAL || !gn_quota_ident(&n->quotas, (enum gn_interface)i, now)) {
		return;
	}
	n->ident_at[i] = now;
	pkt = our_packet(n, GN_IDENT, everyone, GN_KEY_SIZE);
	send_our_key(n, i, &pkt, now);
}

/* Our key, to someone further away. */
static void introduce_to(struct gn_node *n, struct gn_addr whom, int64_t now)
{
	struct gn_packet pkt;

	if (noted_within(&n->ident_to, whom, IDENT_MIN_INTERVAL, now) || !gn_quota_ident_remote(&n->quotas, now)) {
		return;
	}
	note(&n->ident_to, whom, now);
	pkt = our_packet(n, GN_IDENT, whom, GN_KEY_SIZE);
	send_our_key(n, 0, &pkt, now);
}

static void ask_later(struct gn_node *n, struct gn_question *q, int64_t since)
{
	q->since = since;
	q->at = since + draw(n, ASK_DELAY);
}

static void ask_for_key(struct gn_node *n, const struct gn_packet *about, int i, bool compare, int64_t now)
{
	if (noted_within(&n->asked, about->src, ASK_RETRY * ASK_ATTEMPTS, now)) {
		return; /* that is being seen to */
	}
	for (size_t k = 0; k < GN_MAX_QUESTIONS; k++) {
		struct gn_question *q = &n->questions[k];

		if (q->attempt == 0) {
			note(&n->asked, about->src, now);
			q->attempt = 1;
			q->whom = about->src;
			q->relayed = about->relayed;
			q->iface = (enum gn_interface)i;
			q->compare = compare;
			ask_later(n, q, now);
			return;
		}
	}
}

static void ask(struct gn_node *n, struct gn_question *q, int64_t now)
{
	const struct gn_noted *last = noted(&n->asked, q->whom);

	if (n->cfg.cb.knows_key(n->cfg.cb.ctx, q->whom) && !q->compare) {
		q->attempt = 0;
		return;
	}
	/* Unless somebody else asked meanwhile. */
	if ((!last || (int32_t)(last->at - (uint32_t)q->since) <= 0) && gn_quota_ident_request(&n->quotas, now)) {
		struct gn_packet pkt = our_packet(n, GN_IDENT_REQ, q->whom, 0);
		struct gn_path path;

		note(&n->asked, q->whom, now);
		if (!q->relayed) {
			put_on(n, q->iface, &pkt, q->whom, now);
		} else if (!send_routed(n, &pkt, &path, now)) {
			flood(n, &pkt, now);
		}
	}
	if (q->attempt < ASK_ATTEMPTS && !q->compare) {
		q->attempt++;
		ask_later(n, q, now + ASK_RETRY);
	} else {
		q->attempt = 0;
	}
}

/* Something sealed for us does not open. Either it is forged, or one of us has
 * a new key and the other has not noticed, which looks like a neighbour who no
 * longer answers. Exchanging keys tells. */
static void compare_keys(struct gn_node *n, const struct gn_packet *pkt, int i, int64_t now)
{
	if (noted_within(&n->compared, pkt->src, COMPARE_INTERVAL, now)) {
		return;
	}
	note(&n->compared, pkt->src, now);
	if (pkt->relayed) {
		introduce_to(n, pkt->src, now);
	} else {
		introduce(n, i, now);
	}
	ask_for_key(n, pkt, i, true, now);
}

static void drop_held(struct gn_node *n, size_t at)
{
	n->held_count--;
	memmove(&n->held[at], &n->held[at + 1], (n->held_count - at) * sizeof(n->held[0]));
}

/* Keep a packet until we can tell who signed it. Strangers decide how many of
 * these there are, so not many. */
static void hold(struct gn_node *n, const struct gn_packet *pkt, const uint8_t *data, size_t len, int i, int64_t now)
{
	struct gn_held *h;
	size_t theirs = 0;

	for (size_t k = 0; k < n->held_count;) {
		if (now - n->held[k].since >= HOLD_TIME) {
			drop_held(n, k);
		} else {
			theirs += same(n->held[k].src, pkt->src);
			k++;
		}
	}
	if (n->held_count == GN_MAX_HELD || theirs >= GN_HELD_PER_SOURCE) {
		return;
	}
	h = &n->held[n->held_count++];
	h->since = now;
	h->iface = (enum gn_interface)i;
	h->src = pkt->src;
	h->len = (uint8_t)len;
	memcpy(h->data, data, len);
}

/* ------------------------------ our messages ------------------------------ */

static void settle(struct gn_node *n, size_t at, bool acknowledged)
{
	const uint32_t seq = n->outbox[at].seq;

	n->outbox_count--;
	memmove(&n->outbox[at], &n->outbox[at + 1], (n->outbox_count - at) * sizeof(n->outbox[0]));
	n->cfg.cb.settled(n->cfg.cb.ctx, seq, acknowledged);
}

/* `dst` is there, or there is a way to it: what waits for it need not wait any
 * longer. */
static void wake(struct gn_node *n, struct gn_addr dst, int64_t now)
{
	for (size_t k = 0; k < n->outbox_count; k++) {
		struct gn_outgoing *m = &n->outbox[k];
		int64_t at = now;

		if (!same(m->dst, dst)) {
			continue;
		}
		if (m->last_attempt + RETRY_INTERVAL > at) {
			at = m->last_attempt + RETRY_INTERVAL;
		}
		at += draw(n, WAKE_WINDOW);
		m->tries = 0;
		if (at < m->retry_at) {
			m->retry_at = at;
		}
	}
}

static bool first_for_its_destination(const struct gn_node *n, size_t at)
{
	for (size_t k = 0; k < at; k++) {
		if (same(n->outbox[k].dst, n->outbox[at].dst)) {
			return false;
		}
	}
	return true;
}

static void schedule_retry(struct gn_node *n, struct gn_outgoing *m, int64_t now)
{
	int64_t wait = RETRY_INTERVAL;

	if (m->tries < UINT8_MAX) {
		m->tries++;
	}
	for (int k = QUICK_RETRIES; k < m->tries && wait < RETRY_MAX; k++) {
		wait *= 2;
	}
	/* A tenth more at random, so that senders deaf to each other do not
	 * collide at every retry. */
	wait += draw(n, wait / 10);
	m->last_attempt = now;
	m->retry_at = now + wait;
	if (m->retry_at > m->added_at + OUTBOX_EXPIRY) {
		m->retry_at = m->added_at + OUTBOX_EXPIRY;
	}
}

static void attempt_delivery(struct gn_node *n, size_t at, int64_t now)
{
	struct gn_outgoing *m = &n->outbox[at];
	struct gn_packet pkt = {0};
	bool first;

	if (now >= m->added_at + OUTBOX_EXPIRY || !n->cfg.cb.load(n->cfg.cb.ctx, m->seq, payload_of(n))) {
		settle(n, at, false);
		return;
	}
	schedule_retry(n, m, now);

	pkt.src = n->cfg.address;
	pkt.dst = m->dst;
	pkt.seq = m->seq;
	pkt.type = m->type;
	pkt.payload = payload_of(n);
	pkt.payload_len = m->len;
	/* Sealed at each attempt, not once: the key may have changed since. */
	if (!is_sealed_type(m->type)) {
		if (m->is_signed) {
			sign(n, &pkt);
		}
	} else if (!seal(n, &pkt, m->is_signed)) {
		/* Never in the clear instead. Ask for the key, by the same means
		 * and as persistently as we would send the message itself. */
		if (!first_for_its_destination(n, at)) {
			return; /* an earlier message is already asking */
		}
		pkt = our_packet(n, GN_IDENT_REQ, m->dst, 0);
	}

	first = !m->asked_or_sent;
	m->asked_or_sent = true;
	if (!m->last_was_routed && send_routed(n, &pkt, &m->tried.path, now)) {
		m->last_was_routed = true;
		m->tried.any = true;
		m->tried.at = now;
		return;
	}
	/* Either there is no route, or the last attempt trusted one and got no
	 * ACK. A flood does not depend on the table being right. */
	m->last_was_routed = false;
	flood(n, &pkt, now);
	if (!first) {
		struct gn_path path;

		/* Not on the first attempt: a node that has just booted knows
		 * nobody, and asking then would be noise. */
		if (!gn_router_path(&n->router, m->dst, now, &path)) {
			gn_router_query(&n->router, m->dst, now);
		}
	}
}

static struct gn_outgoing *add_outgoing(struct gn_node *n, const struct gn_message *msg, int64_t now)
{
	struct gn_outgoing *m = &n->outbox[n->outbox_count++];

	memset(m, 0, sizeof(*m));
	m->added_at = now - SECONDS(msg->age);
	m->last_attempt = now - RETRY_INTERVAL;
	m->dst = msg->dst;
	m->seq = msg->seq;
	m->type = msg->type;
	m->len = msg->len;
	m->is_signed = msg->is_signed;
	return m;
}

int gn_node_send(struct gn_node *n, struct gn_addr dst, enum gn_type type, const uint8_t *text, size_t len,
		 bool is_signed, uint32_t *seq, int64_t now)
{
	const size_t limit = is_signed ? GN_SIGNED_PAYLOAD_MAX : GN_PAYLOAD_MAX;
	struct gn_message msg = {0};

	n->now = now;
	if (same(dst, everyone)) {
		return GN_ERR_ADDRESSEE;
	}
	if (!is_sealed_type((uint8_t)type) && type != GN_GAME_STATE && type != GN_GAME_ACTION) {
		return GN_ERR_TYPE;
	}
	if (len + (is_sealed_type((uint8_t)type) ? GN_TAG_SIZE : 0) > limit) {
		return GN_ERR_TOO_LONG;
	}
	if (n->outbox_count == GN_MAX_OUTBOX) {
		return GN_ERR_OUTBOX_FULL;
	}
	msg.dst = dst;
	msg.seq = next_seq(n);
	msg.type = (uint8_t)type;
	msg.len = (uint8_t)len;
	msg.is_signed = is_signed;
	if (n->muted || !n->cfg.cb.store(n->cfg.cb.ctx, &msg, text)) {
		return GN_ERR_STORAGE;
	}
	*seq = msg.seq;
	add_outgoing(n, &msg, now);
	attempt_delivery(n, n->outbox_count - 1u, now);
	return 0;
}

bool gn_node_resume(struct gn_node *n, const struct gn_message *msg, int64_t now)
{
	struct gn_outgoing *m;

	if (n->outbox_count == GN_MAX_OUTBOX) {
		return false;
	}
	m = add_outgoing(n, msg, now);
	m->added_at -= AGE_LOST;
	m->retry_at = now + draw(n, RETRY_INTERVAL);
	return true;
}

int gn_node_broadcast(struct gn_node *n, const uint8_t *text, size_t len, int64_t now)
{
	struct gn_packet pkt;

	n->now = now;
	if (len > GN_BROADCAST_TEXT_MAX) {
		return GN_ERR_TOO_LONG;
	}
	pkt = our_packet(n, GN_BROADCAST, everyone, (uint8_t)(GN_KEY_SIZE + len));
	memcpy(payload_of(n), n->cfg.public_key, GN_KEY_SIZE);
	if (len) {
		memcpy(payload_of(n) + GN_KEY_SIZE, text, len);
	}
	sign(n, &pkt);
	for (int i = 0; i < GN_INTERFACES; i++) {
		if (on(n, i)) {
			put_on(n, i, &pkt, gn_router_digest(&n->router, (enum gn_interface)i, now), now);
		}
	}
	return 0;
}

/* ----------------------------- acknowledging ------------------------------ */

static struct gn_delivered *delivered(struct gn_node *n, uint64_t name)
{
	struct gn_delivered *d;

	for (size_t k = 0; k < n->delivered_ring.count; k++) {
		if (n->delivered[k].name == name) {
			return &n->delivered[k];
		}
	}
	d = &n->delivered[ring_add(&n->delivered_ring, GN_MAX_DELIVERED)];
	memset(d, 0, sizeof(*d));
	d->name = name;
	return d;
}

static void acknowledge(struct gn_node *n, const struct gn_packet *msg, uint64_t name, int i, int64_t now)
{
	struct gn_delivered *d = delivered(n, name);
	struct gn_packet ack = our_packet(n, GN_ACK, msg->src, 4);
	uint8_t *payload = payload_of(n);

	payload[0] = (uint8_t)(msg->seq >> 24);
	payload[1] = (uint8_t)(msg->seq >> 16);
	payload[2] = (uint8_t)(msg->seq >> 8);
	payload[3] = (uint8_t)msg->seq;
	if (!seal(n, &ack, msg->signature != NULL)) {
		return;
	}
	if (d->ack.any) {
		/* A retry means that the last ACK never arrived. */
		gn_router_distrust(&n->router, msg->src, &d->ack.path, d->ack.at, now);
		d->ack.any = false;
		flood(n, &ack, now);
		return;
	}
	if (send_routed(n, &ack, &d->ack.path, now)) {
		d->ack.any = true;
	} else if (!msg->relayed) {
		/* It came straight from its sender, so the answer goes straight
		 * back. If that fails there will be a retry, and we flood. */
		d->ack.path.cost = n->router.iface[i].hop_cost;
		d->ack.path.next_hop = msg->src;
		d->ack.path.iface = (enum gn_interface)i;
		d->ack.any = true;
		put_on(n, i, &ack, msg->src, now);
	} else {
		flood(n, &ack, now);
		/* The sender will retry, and by then we may know the way back. */
		gn_router_query(&n->router, msg->src, now);
	}
	d->ack.at = now;
}

static void on_ack(struct gn_node *n, const struct gn_packet *pkt, enum gn_trust trust, int64_t now)
{
	uint8_t *acked = payload_of(n);
	uint32_t seq;

	if (pkt->payload_len == 4) {
		memcpy(acked, pkt->payload, 4);
	} else if (pkt->payload_len != 4 + GN_TAG_SIZE || !n->cfg.cb.open(n->cfg.cb.ctx, pkt, acked)) {
		return;
	}
	seq = (uint32_t)acked[0] << 24 | (uint32_t)acked[1] << 16 | (uint32_t)acked[2] << 8 | acked[3];

	for (size_t k = 0; k < n->outbox_count; k++) {
		const struct gn_outgoing m = n->outbox[k];

		if (m.seq != seq || !same(m.dst, pkt->src)) {
			continue;
		}
		if (trust == GN_TRUST_UNSIGNED && (m.is_signed || is_sealed_type(m.type))) {
			return; /* anyone could have sent that */
		}
		settle(n, k, true);
		if (m.tried.any && !m.last_was_routed) {
			/* The flood got there and the route had not. */
			gn_router_distrust(&n->router, pkt->src, &m.tried.path, m.tried.at, now);
		}
		wake(n, pkt->src, now);
		return;
	}
}

/* ------------------------------ for others -------------------------------- */

/* A call to everybody that says nothing: only that its sender is there. */
static bool is_presence(const struct gn_packet *pkt)
{
	return pkt->type == GN_BROADCAST && pkt->payload_len == GN_KEY_SIZE;
}

/* May the sender of a packet still spend our airtime on `i`? */
static bool will_carry(struct gn_node *n, struct gn_addr src, enum gn_trust trust, bool call, size_t len, int from,
		       int i, int64_t now)
{
	const uint32_t airtime = n->cfg.cb.airtime(n->cfg.cb.ctx, (enum gn_interface)i, len);
	const enum gn_interface iface = (enum gn_interface)i;

	if (trust == GN_TRUST_UNSIGNED) {
		return gn_quota_unsigned(&n->quotas, (enum gn_interface)from, iface, airtime, now);
	}
	if (trust != GN_TRUST_UNKNOWN && n->cfg.cb.is_acquaintance(n->cfg.cb.ctx, src)) {
		return gn_quota_acquaintance(&n->quotas, src, iface, call, airtime, now);
	}
	return gn_quota_strangers(&n->quotas, (enum gn_interface)from, iface, call, airtime, now);
}

static int64_t latest(const struct gn_relay *r)
{
	int64_t due = -1; /* none */

	for (int i = 0; i < GN_INTERFACES; i++) {
		if (r->due[i] != GN_NEVER && r->due[i] > due) {
			due = r->due[i];
		}
	}
	return due;
}

/* A place for a packet to be repeated. If there is none, somebody else will
 * repeat a flood (0). An emergency (1) takes its place, and one of an
 * acquaintance (2) that of a stranger's: of those that matter least, the one
 * that has longest to wait. */
static struct gn_relay *relay_slot(struct gn_node *n, uint8_t rank)
{
	struct gn_relay *least = NULL;

	for (size_t k = 0; k < GN_MAX_RELAYS; k++) {
		struct gn_relay *r = &n->relays[k];

		if (latest(r) < 0) {
			return r;
		}
		if (!least || r->rank < least->rank || (r->rank == least->rank && latest(r) > latest(least))) {
			least = r;
		}
	}
	return least->rank < rank ? least : NULL;
}

/* Repeat a packet on every interface, each after a random part of `window`. A
 * flood goes back where it `came_by` only on the mesh: there is a hop between
 * any two flats, and no table that knows the way through them (R10). */
static void relay_later(struct gn_node *n, const struct gn_packet *pkt, uint64_t name, enum gn_trust trust,
			const uint8_t *data, size_t len, int came_by, int64_t window, int64_t now)
{
	const bool broadcast = pkt->type == GN_BROADCAST;
	const int except = broadcast || came_by == GN_MESH ? -1 : came_by;
	struct gn_relay *r;
	uint8_t rank = 0;

	if ((n->up & ~(except < 0 ? 0 : 1 << except)) == 0) {
		return;
	}
	if (broadcast && !is_presence(pkt)) {
		rank = trust != GN_TRUST_UNKNOWN && n->cfg.cb.is_acquaintance(n->cfg.cb.ctx, pkt->src) ? 2 : 1;
	}
	r = relay_slot(n, rank);
	if (!r) {
		return;
	}
	r->name = name;
	r->trust = trust;
	r->src = pkt->src;
	r->broadcast = broadcast;
	r->rank = rank;
	r->came_by = (uint8_t)came_by;
	r->len = (uint8_t)len;
	memcpy(r->data, data, len);
	for (int i = 0; i < GN_INTERFACES; i++) {
		r->due[i] = on(n, i) && i != except ? now + draw(n, window) : GN_NEVER;
	}
}

static void repeat(struct gn_node *n, struct gn_relay *r, int i, int64_t now)
{
	const enum gn_interface iface = (enum gn_interface)i;
	struct gn_claim claim = {GN_ALWAYS_WANTED, r->name};

	if (r->broadcast) {
		claim.until = GN_UNLESS_COPIED;
	} else if (i != r->came_by) {
		claim.until = GN_UNLESS_HEARD;
	}
	r->due[i] = GN_NEVER;
	if (on(n, i) && gn_node_still_wanted(n, iface, claim, now) &&
	    will_carry(n, r->src, r->trust, r->rank > 0, r->len, r->came_by, i, now)) {
		gn_packet_relay(r->data, r->len,
				r->broadcast ? gn_router_digest(&n->router, iface, now) : everyone);
		n->cfg.cb.transmit(n->cfg.cb.ctx, iface, r->data, r->len, claim);
	}
}

/* We were named as the next hop. The way on may well be the interface the
 * packet came in on: that is how two stations deaf to each other talk through a
 * third. */
static void forward(struct gn_node *n, const struct gn_packet *pkt, uint64_t name, enum gn_trust trust, uint8_t *data,
		    size_t len, int i, int64_t now)
{
	const struct gn_claim claim = {GN_ALWAYS_WANTED, 0};
	struct gn_path path;

	if (!gn_router_path(&n->router, pkt->dst, now, &path)) {
		gn_router_refuse(&n->router, pkt->dst, (enum gn_interface)i, now);
		relay_later(n, pkt, name, trust, data, len, i, FLOOD_WINDOW, now);
		return;
	}
	if (will_carry(n, pkt->src, trust, false, len, i, path.iface, now)) {
		was_on_air(recall(n, name), path.iface, now);
		gn_packet_relay(data, len, path.next_hop);
		n->cfg.cb.transmit(n->cfg.cb.ctx, path.iface, data, len, claim);
	}
}

/* ------------------------------- receiving -------------------------------- */

static void count_copy(struct gn_node *n, struct gn_recent *r, const struct gn_packet *pkt, int i, int64_t now)
{
	if (same(pkt->next, gn_router_digest(&n->router, (enum gn_interface)i, now)) && r->equal_copies[i] < UINT8_MAX) {
		r->equal_copies[i]++;
	}
}

static void on_broadcast(struct gn_node *n, const struct gn_packet *pkt, uint64_t name, enum gn_trust trust,
			 const uint8_t *data, size_t len, int i, int64_t now)
{
	struct gn_recent *r = recall(n, name);
	struct gn_packet text = *pkt;

	if (pkt->payload_len < GN_KEY_SIZE) {
		return;
	}
	r->flags |= BROADCAST;
	count_copy(n, r, pkt, i, now);
	text.payload += GN_KEY_SIZE;
	text.payload_len = (uint8_t)(text.payload_len - GN_KEY_SIZE);
	if (trust != GN_TRUST_UNKNOWN && text.payload_len) {
		n->cfg.cb.deliver(n->cfg.cb.ctx, &text, trust);
	}
	/* On every interface, the one it came from included: someone who hears us
	 * may be deaf to whoever we heard. */
	relay_later(n, pkt, name, trust, data, len, i, BROADCAST_WINDOW, now);
}

/* A packet for us alone. */
static void on_unicast(struct gn_node *n, const struct gn_packet *pkt, uint64_t name, enum gn_trust trust,
		       enum gn_freshness fresh, int i, int64_t now)
{
	if (fresh == GN_OLD || fresh == GN_LATER) {
		return;
	}
	switch (pkt->type) {
	case GN_ACK:
		on_ack(n, pkt, trust, now);
		break;
	case GN_IDENT_REQ:
		if (pkt->relayed) {
			introduce_to(n, pkt->src, now);
		} else {
			introduce(n, i, now);
		}
		break;
	case GN_MSG:
	case GN_APP_DATA:
		if (fresh == GN_NEW) {
			struct gn_packet text = *pkt;

			if (!n->cfg.cb.open(n->cfg.cb.ctx, pkt, payload_of(n))) {
				return;
			}
			text.payload = payload_of(n);
			text.payload_len = (uint8_t)(text.payload_len - GN_TAG_SIZE);
			if (!n->cfg.cb.deliver(n->cfg.cb.ctx, &text, trust)) {
				return;
			}
			/* Not before: when it came again after a power cut, we
			 * would acknowledge a message nobody has seen. */
			n->cfg.cb.message_kept(n->cfg.cb.ctx, pkt);
		}
		acknowledge(n, pkt, name, i, now);
		break;
	case GN_GAME_STATE:
	case GN_GAME_ACTION:
		n->cfg.cb.deliver(n->cfg.cb.ctx, pkt, trust);
		break;
	default: /* an IDENT has already said everything it has to say */
		break;
	}
}

/* `just_met`: this was held until the key of its sender arrived. */
static void handle(struct gn_node *n, uint8_t *data, size_t len, int i, bool just_met, int64_t now)
{
	const enum gn_interface iface = (enum gn_interface)i;
	enum gn_freshness fresh = GN_NEW;
	struct gn_recent *recent;
	struct gn_packet pkt;
	enum gn_trust trust;
	uint64_t name;

	if (gn_packet_decode(&pkt, data, len) != 0) {
		return;
	}
	if (same(pkt.src, n->cfg.address)) {
		/* Our own packet coming back from a relay, or a second us. If the
		 * latter, let it find out as well. */
		if (n->cfg.cb.impersonates_us(n->cfg.cb.ctx, &pkt)) {
			introduce(n, i, now);
		}
		return;
	}

	name = name_of(n, &pkt);
	recent = recall(n, name);
	was_on_air(recent, i, now);
	gn_router_overheard(&n->router, &pkt, iface, now);
	if (recent->flags & BROADCAST) {
		count_copy(n, recent, &pkt, i, now);
		return;
	}

	const bool to_all = same(pkt.dst, everyone);
	const bool to_us = same(pkt.dst, n->cfg.address);

	trust = n->cfg.cb.judge(n->cfg.cb.ctx, &pkt);
	if (trust == GN_TRUST_DROP) {
		const bool sealed = is_sealed_type(pkt.type) ||
				    (pkt.type == GN_ACK && pkt.payload_len == 4 + GN_TAG_SIZE);

		if (to_us && sealed && !n->cfg.cb.has_conflict(n->cfg.cb.ctx, pkt.src)) {
			compare_keys(n, &pkt, i, now);
		}
		return;
	}
	if (just_met) {
		trust = GN_TRUST_FIRST_CONTACT; /* judged by a key that arrived after it did */
	}
	if (trust == GN_TRUST_UNKNOWN && to_all && pkt.type == GN_BROADCAST) {
		/* It comes with its key, which is not the one we know for this address. Our user decides
		 * whom to believe, but not for others. */
		on_broadcast(n, &pkt, name, trust, data, len, i, now);
		return;
	}
	if (trust == GN_TRUST_UNKNOWN && (to_all || to_us || !pkt.relayed)) {
		ask_for_key(n, &pkt, i, false, now);
		if (to_all || to_us) {
			hold(n, &pkt, data, len, i, now);
			return;
		}
	}

	if (trust >= GN_TRUST_FIRST_CONTACT && (to_all || to_us || !pkt.relayed)) {
		fresh = n->cfg.cb.freshness(n->cfg.cb.ctx, &pkt);
		if (fresh == GN_NEW) {
			gn_router_received(&n->router, &pkt, iface, now);
			wake(n, pkt.src, now);
		}
		if ((to_all || to_us) && is_sealed_type(pkt.type)) {
			fresh = n->cfg.cb.message_freshness(n->cfg.cb.ctx, &pkt);
		}
	}
	if (trust == GN_TRUST_FIRST_CONTACT && !just_met) {
		n->met_somebody = true;
		n->met = pkt.src;
	}

	if (to_all) {
		if (fresh == GN_NEW && pkt.type == GN_ROUTE) {
			gn_router_route(&n->router, &pkt, iface, now);
		} else if (fresh == GN_NEW && pkt.type == GN_BROADCAST) {
			on_broadcast(n, &pkt, name, trust, data, len, i, now);
		}
		return;
	}
	if (pkt.type == GN_IDENT_REQ) {
		note(&n->asked, pkt.dst, now);
	}
	const bool named = same(pkt.next, n->cfg.address);
	if (!to_us && !named && !same(pkt.next, everyone)) {
		/* Somebody else's to forward. Not marked as acted on: if the route
		 * turns out to pass through here too, it is not a duplicate. */
		return;
	}
	if ((recent->flags & ACTED_ON) && (uint32_t)now - recent->acted_on < DEDUP_WINDOW) {
		return;
	}
	recent->flags |= ACTED_ON;
	recent->acted_on = (uint32_t)now;

	if (to_us) {
		on_unicast(n, &pkt, name, trust, fresh, i, now);
	} else if (named) {
		forward(n, &pkt, name, trust, data, len, i, now);
	} else {
		relay_later(n, &pkt, name, trust, data, len, i, FLOOD_WINDOW, now);
	}
}

static void on_new_key(struct gn_node *n, struct gn_addr whose, int64_t now)
{
	for (size_t k = 0; k < n->outbox_count;) {
		struct gn_outgoing *m = &n->outbox[k];
		const uint8_t before = n->outbox_count;

		if (same(m->dst, whose) && is_sealed_type(m->type)) {
			m->last_was_routed = false; /* asking for the key says nothing about the way */
			m->tried.any = false;
			attempt_delivery(n, k, now);
		}
		k += n->outbox_count == before;
	}
	for (size_t k = 0; k < n->held_count;) {
		if (same(n->held[k].src, whose)) {
			handle(n, n->held[k].data, n->held[k].len, n->held[k].iface, true, now);
			drop_held(n, k);
		} else {
			k++;
		}
	}
}

void gn_node_receive(struct gn_node *n, enum gn_interface iface, uint8_t *data, size_t len, int64_t now)
{
	if (!on(n, iface)) {
		return; /* it was on its way when the link went */
	}
	n->now = now;
	handle(n, data, len, iface, false, now);
	if (n->met_somebody) {
		n->met_somebody = false;
		on_new_key(n, n->met, now);
	}
}

/* ----------------------- what the router asks of us ----------------------- */

static void router_send(void *ctx, enum gn_interface iface, enum gn_type type, const uint8_t *payload, size_t len)
{
	struct gn_node *n = ctx;
	struct gn_packet pkt;

	if (type == GN_BEACON && !n->introduced) {
		/* Nobody has met us: say who we are, not just that we are here.
		 * After a reboot they have, and whoever has not can ask. */
		if (!(n->announced >> iface & 1)) {
			n->announced |= (uint8_t)(1 << iface);
			introduce(n, iface, n->now);
			return;
		}
		n->introduced = true;
		n->cfg.cb.store_introduced(n->cfg.cb.ctx);
	}
	if (len) {
		memcpy(payload_of(n), payload, len);
	}
	pkt = our_packet(n, (uint8_t)type, everyone, (uint8_t)len);
	sign(n, &pkt);
	put_on(n, iface, &pkt, everyone, n->now);
}

static uint32_t router_random(void *ctx, uint32_t max)
{
	return draw(ctx, max);
}

static bool router_is_acquaintance(void *ctx, struct gn_addr addr)
{
	const struct gn_node *n = ctx;

	return n->cfg.cb.is_acquaintance(n->cfg.cb.ctx, addr);
}

static bool router_may_refuse(void *ctx)
{
	struct gn_node *n = ctx;

	return gn_quota_refusal(&n->quotas, n->now);
}

static void router_new_route(void *ctx, struct gn_addr addr)
{
	struct gn_node *n = ctx;

	wake(n, addr, n->now);
}

/* --------------------------------- timers --------------------------------- */

void gn_node_init(struct gn_node *n, const struct gn_node_config *cfg, int64_t now)
{
	const struct gn_router_callbacks router = {
		n, router_send, router_random, router_is_acquaintance, router_may_refuse, router_new_route,
	};

	memset(n, 0, sizeof(*n));
	n->cfg = *cfg;
	n->now = now;
	n->seq = n->seq_reserved = cfg->seq;
	n->introduced = cfg->introduced;
	n->save_at = now + SAVE_FIRST;
	for (int i = 0; i < GN_INTERFACES; i++) {
		n->ident_at[i] = now - IDENT_MIN_INTERVAL;
		for (size_t k = 0; k < GN_MAX_RELAYS; k++) {
			n->relays[k].due[i] = GN_NEVER;
		}
	}
	gn_router_init(&n->router, cfg->address, &router, now);
}

void gn_node_attach(struct gn_node *n, enum gn_interface iface, uint8_t hop_cost, int64_t now)
{
	n->now = now;
	n->attached |= (uint8_t)(1 << iface);
	n->up |= (uint8_t)(1 << iface);
	gn_router_attach(&n->router, iface, hop_cost, now);
}

void gn_node_switch(struct gn_node *n, enum gn_interface iface, bool up, int64_t now)
{
	const uint8_t bit = (uint8_t)(1 << iface);

	if (!(n->attached & bit)) {
		return;
	}
	n->now = now;
	n->up = (uint8_t)(up ? n->up | bit : n->up & ~bit);
	gn_router_switch(&n->router, iface, up, now);
}

void gn_node_leave(struct gn_node *n, enum gn_interface iface, int64_t now)
{
	if (on(n, iface)) {
		n->now = now;
		gn_router_leave(&n->router, iface, now);
		n->up &= (uint8_t)~(1 << iface);
	}
}

int64_t gn_node_next(const struct gn_node *n)
{
	int64_t next = gn_router_next(&n->router);

	next = n->save_at < next ? n->save_at : next;
	for (size_t k = 0; k < n->outbox_count; k++) {
		next = n->outbox[k].retry_at < next ? n->outbox[k].retry_at : next;
	}
	for (size_t k = 0; k < GN_MAX_QUESTIONS; k++) {
		next = n->questions[k].attempt && n->questions[k].at < next ? n->questions[k].at : next;
	}
	for (size_t k = 0; k < GN_MAX_RELAYS; k++) {
		for (int i = 0; i < GN_INTERFACES; i++) {
			next = n->relays[k].due[i] < next ? n->relays[k].due[i] : next;
		}
	}
	return next;
}

void gn_node_run(struct gn_node *n, int64_t now)
{
	int64_t due;

	n->now = now;
	while ((due = gn_node_next(n)) <= now) {
		gn_router_run(&n->router, now);
		if (n->save_at <= due) {
			for (size_t k = 0; k < n->outbox_count; k++) {
				n->cfg.cb.store_age(n->cfg.cb.ctx, n->outbox[k].seq,
						    (uint32_t)((now - n->outbox[k].added_at) / 1000));
			}
			n->save_at = now + SAVE_INTERVAL;
		}
		for (size_t k = 0; k < n->outbox_count;) {
			const uint8_t before = n->outbox_count;

			if (n->outbox[k].retry_at <= due) {
				attempt_delivery(n, k, now);
			}
			k += n->outbox_count == before;
		}
		for (size_t k = 0; k < GN_MAX_QUESTIONS; k++) {
			if (n->questions[k].attempt && n->questions[k].at <= due) {
				ask(n, &n->questions[k], now);
			}
		}
		for (size_t k = 0; k < GN_MAX_RELAYS; k++) {
			for (int i = 0; i < GN_INTERFACES; i++) {
				if (n->relays[k].due[i] <= due) {
					repeat(n, &n->relays[k], i, now);
				}
			}
		}
	}
}
