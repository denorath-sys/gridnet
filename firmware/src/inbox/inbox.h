/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Messages that have arrived and that the user's Terminal has not fetched yet.
 * They are in struct gn_storage, so a power cut does not lose them. The rules
 * are in docs/threat-model.md (D9); the reference is inbox.py in
 * tools/protocol-sim, and firmware/tests holds this to it.
 *
 * A message in here has been acknowledged, so it is never dropped: when there is
 * no room, a new one is not taken, and its sender keeps it. A broadcast is
 * acknowledged by nobody and comes only once, so there it is the oldest that
 * makes room.
 *
 * The Terminal fetches like this, and may break off at any point:
 *
 *     while (gn_inbox_next(&inbox, 0, &msg, text)) {
 *             store it over there, and only then
 *             gn_inbox_remove(&inbox, msg.id);
 *     }
 *
 * If it breaks off between the two, it sees the same `id` again.
 */
#ifndef GRIDNET_INBOX_H
#define GRIDNET_INBOX_H

#include "../auth/auth.h"
#include "../storage/storage.h"

#define GN_MAX_MESSAGES 96
#define GN_MAX_MESSAGES_FROM_STRANGERS 48
#define GN_MAX_MESSAGES_PER_SENDER 24
#define GN_MAX_BROADCASTS 32
#define GN_MAX_BROADCASTS_FROM_STRANGERS 16
#define GN_MAX_BROADCASTS_PER_SENDER 4

struct gn_inbox {
	struct gn_storage *storage;
	struct gn_auth *auth;
	/* For whoever is there to show it now; may be NULL. `id` is what it is
	 * kept under, or 0 if this is the only chance to see it: a game packet,
	 * because nobody wants the move of an hour ago, or a broadcast there is
	 * no room for. */
	void (*arrived)(void *ctx, const struct gn_packet *pkt, enum gn_trust trust, uint32_t id);
	void *ctx;
	uint8_t text[GN_PAYLOAD_MAX];
};

/* After gn_storage_load_auth(). If the power failed when a message was kept but
 * its number not yet, this makes up for it. Otherwise its sender's next try would
 * be another message, if this one has been fetched by then. */
void gn_inbox_resume(struct gn_inbox *in);

/* See deliver() in struct gn_node_callbacks. `inbox` is a struct gn_inbox. */
bool gn_inbox_deliver(void *inbox, const struct gn_packet *pkt, enum gn_trust trust);

/* The first message after number `after`, in the order they arrived. False if
 * there is none. `text` has room for GN_PAYLOAD_MAX. */
bool gn_inbox_next(struct gn_inbox *in, uint32_t after, struct gn_kept_message *msg, uint8_t *text);
/* How many hours `msg` has been here, at least: we cannot know for how long we
 * were switched off. */
uint32_t gn_inbox_age(const struct gn_inbox *in, const struct gn_kept_message *msg);
/* The Terminal has it. */
bool gn_inbox_remove(struct gn_inbox *in, uint32_t id);

#endif
