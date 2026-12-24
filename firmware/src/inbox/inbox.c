/* SPDX-License-Identifier: GPL-3.0-only */
#include "inbox.h"

#include <string.h>

static bool same(struct gn_addr a, struct gn_addr b)
{
	return memcmp(a.b, b.b, GN_ADDR_SIZE) == 0;
}

/* It comes again if the power failed before its number was stored. */
static uint32_t kept_as(struct gn_inbox *in, const struct gn_packet *pkt)
{
	for (size_t i = 0; i < GN_MAX_KEPT; i++) {
		const struct gn_kept *k = &in->storage->kept[i];
		struct gn_kept_message msg;

		if (k->id && same(k->src, pkt->src) && k->type == pkt->type &&
		    gn_storage_kept(in->storage, k->id, &msg, in->text) && msg.seq == pkt->seq &&
		    msg.len == pkt->payload_len && memcmp(in->text, pkt->payload, msg.len) == 0) {
			return k->id;
		}
	}
	return 0;
}

void gn_inbox_resume(struct gn_inbox *in)
{
	for (size_t i = 0; i < GN_MAX_KEPT; i++) {
		const struct gn_kept *k = &in->storage->kept[i];
		struct gn_packet pkt = {0};
		struct gn_kept_message msg;

		if (k->id && k->type != GN_BROADCAST && gn_storage_kept(in->storage, k->id, &msg, in->text)) {
			pkt.src = msg.src;
			pkt.seq = msg.seq;
			if (gn_auth_message_freshness(in->auth, &pkt) == GN_NEW) {
				gn_auth_message_kept(in->auth, &pkt);
			}
		}
	}
}

struct tally {
	unsigned count;
	uint32_t oldest; /* id; 0 if there is none */
};

static void count(struct tally *t, uint32_t id)
{
	t->count++;
	if (!t->oldest || id < t->oldest) {
		t->oldest = id;
	}
}

/* False if there is no room. If `*replaces` is not 0 then, that one has to go. */
static bool room_for(const struct gn_inbox *in, const struct gn_packet *pkt, bool known, uint32_t *replaces)
{
	const bool broadcast = pkt->type == GN_BROADCAST;
	struct tally all = {0, 0}, strangers = {0, 0}, theirs = {0, 0};

	*replaces = 0;
	for (size_t i = 0; i < GN_MAX_KEPT; i++) {
		const struct gn_kept *k = &in->storage->kept[i];

		if (!k->id || (k->type == GN_BROADCAST) != broadcast) {
			continue;
		}
		count(&all, k->id);
		if (!k->known) {
			count(&strangers, k->id);
		}
		if (same(k->src, pkt->src)) {
			count(&theirs, k->id);
		}
	}
	if (!broadcast) {
		return all.count < GN_MAX_MESSAGES && theirs.count < GN_MAX_MESSAGES_PER_SENDER &&
		       (known || strangers.count < GN_MAX_MESSAGES_FROM_STRANGERS);
	}
	if (theirs.count >= GN_MAX_BROADCASTS_PER_SENDER) {
		*replaces = theirs.oldest;
	} else if (all.count >= GN_MAX_BROADCASTS || (!known && strangers.count >= GN_MAX_BROADCASTS_FROM_STRANGERS)) {
		*replaces = strangers.count ? strangers.oldest : all.oldest;
		return known || strangers.count;
	}
	return true;
}

/* The number it is kept under; 0 if it cannot be. */
static uint32_t keep(struct gn_inbox *in, const struct gn_packet *pkt, enum gn_trust trust)
{
	struct gn_kept_message msg = {0};
	uint32_t replaces;

	msg.src = pkt->src;
	msg.seq = pkt->seq;
	msg.type = pkt->type;
	msg.len = pkt->payload_len;
	msg.trust = trust;
	msg.known = gn_auth_is_acquaintance(in->auth, pkt->src);
	if (!room_for(in, pkt, msg.known, &replaces) ||
	    (pkt->type == GN_BROADCAST && !gn_auth_take_broadcast(in->auth, pkt->src)) ||
	    (replaces && !gn_storage_drop(in->storage, replaces)) ||
	    !gn_storage_keep(in->storage, &msg, pkt->payload)) {
		return 0;
	}
	return msg.id;
}

bool gn_inbox_deliver(void *inbox, const struct gn_packet *pkt, enum gn_trust trust)
{
	struct gn_inbox *in = inbox;
	const bool game = pkt->type == GN_GAME_STATE || pkt->type == GN_GAME_ACTION;
	uint32_t id = 0;

	if (!game) {
		id = kept_as(in, pkt);
		id = id ? id : keep(in, pkt, trust);
		if (!id && pkt->type != GN_BROADCAST) {
			return false; /* it will come again */
		}
	}
	if (in->arrived) {
		in->arrived(in->ctx, pkt, trust, id);
	}
	return id || game;
}

bool gn_inbox_next(struct gn_inbox *in, uint32_t after, struct gn_kept_message *msg, uint8_t *text)
{
	uint32_t next = 0;

	for (size_t i = 0; i < GN_MAX_KEPT; i++) {
		const uint32_t id = in->storage->kept[i].id;

		if (id > after && (!next || id < next)) {
			next = id;
		}
	}
	return next && gn_storage_kept(in->storage, next, msg, text);
}

uint32_t gn_inbox_age(const struct gn_inbox *in, const struct gn_kept_message *msg)
{
	return in->storage->hours - msg->hour;
}

bool gn_inbox_remove(struct gn_inbox *in, uint32_t id)
{
	return gn_storage_drop(in->storage, id);
}
