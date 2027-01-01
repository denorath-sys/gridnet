/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * A GRIDNET device: what to do with a packet that arrives, how to get one of
 * our own delivered, and what to repeat for others. The rules are in
 * docs/protocol.md, docs/routing.md (R8, R9) and docs/threat-model.md (D4, D9);
 * the reference is node.py in tools/protocol-sim, and firmware/tests holds this
 * to it.
 *
 * Plain C99, no RTOS, no allocation. One task owns a struct gn_node, and none
 * of the functions may be called from inside a callback, except
 * gn_node_still_wanted(). Time is milliseconds since boot.
 *
 *     gn_node_init(&n, &config, now);
 *     gn_node_attach(&n, GN_PLC, 4, now);
 *     for each message kept from before the reboot: gn_node_resume(&n, ...);
 *     for (;;) {
 *             wait for a packet, at most until gn_node_next(&n);
 *             gn_node_run(&n, now);
 *             gn_node_receive(&n, iface, data, len, now);
 *     }
 *
 * Whom to believe is decided elsewhere, behind the callbacks: keys and all
 * cryptography belong on the ESP32-C3 (docs/threat-model.md D5).
 */
#ifndef GRIDNET_NODE_H
#define GRIDNET_NODE_H

#include "../protocol/packet.h"
#include "../protocol/trust.h"
#include "../router/router.h"
#include "quota.h"
#include "siphash.h"

#define GN_TEXT_MAX (GN_PAYLOAD_MAX - GN_TAG_SIZE)               /* 214, sealed */
#define GN_SIGNED_TEXT_MAX (GN_SIGNED_PAYLOAD_MAX - GN_TAG_SIZE) /* 150 */
#define GN_BROADCAST_TEXT_MAX (GN_SIGNED_PAYLOAD_MAX - GN_KEY_SIZE) /* 134 */

#define GN_MAX_OUTBOX 32
#define GN_MAX_RECENT 64
#define GN_MAX_DELIVERED 16
#define GN_MAX_NOTED 16
#define GN_MAX_QUESTIONS 16
#define GN_MAX_HELD 4
#define GN_HELD_PER_SOURCE 2
#define GN_MAX_RELAYS 6

enum gn_node_error {
	GN_ERR_TOO_LONG = -10,
	GN_ERR_OUTBOX_FULL = -11,
	GN_ERR_STORAGE = -12,
	GN_ERR_ADDRESSEE = -13, /* messages go to one node; see gn_node_broadcast() */
};

/* When a packet that waits for the channel has become pointless. */
struct gn_claim {
	enum { GN_ALWAYS_WANTED, GN_UNLESS_HEARD, GN_UNLESS_COPIED } until;
	uint64_t name;
};

/* A message of ours as it is kept in flash until it is acknowledged. */
struct gn_message {
	struct gn_addr dst;
	uint32_t seq;
	uint32_t age; /* seconds */
	uint8_t type;
	uint8_t len; /* of the text */
	bool is_signed;
};

struct gn_node_callbacks {
	void *ctx;

	/* Put a packet on `iface` when the channel is free. `data` is only valid
	 * during the call. If it has to wait, ask gn_node_still_wanted() before
	 * sending it. */
	void (*transmit)(void *ctx, enum gn_interface iface, const uint8_t *data, size_t len, struct gn_claim claim);
	/* How long a packet of `len` bytes occupies `iface`, preamble and all, in
	 * microseconds. */
	uint32_t (*airtime)(void *ctx, enum gn_interface iface, size_t len);
	/* A random number from 0 to `max`, both included. */
	uint32_t (*random)(void *ctx, uint32_t max);

	/* --- Whom to believe --- */
	/* Pins the key of an address never seen before. */
	enum gn_trust (*judge)(void *ctx, const struct gn_packet *pkt);
	/* `pkt` claims our address. Is it validly signed by somebody else? */
	bool (*impersonates_us)(void *ctx, const struct gn_packet *pkt);
	/* Did somebody already sign in the name of `addr` with another key than
	 * the pinned one? Then the user knows, and there is nothing to find out. */
	bool (*has_conflict)(void *ctx, struct gn_addr addr);
	/* Only asked about packets that are signed or sealed by a pinned key:
	 * record the number and say whether it was just sent; say whether this
	 * message has not been delivered before; and record that it now has. */
	enum gn_freshness (*freshness)(void *ctx, const struct gn_packet *pkt);
	enum gn_freshness (*message_freshness)(void *ctx, const struct gn_packet *pkt);
	void (*message_kept)(void *ctx, const struct gn_packet *pkt);
	bool (*knows_key)(void *ctx, struct gn_addr addr);
	bool (*is_acquaintance)(void *ctx, struct gn_addr addr);

	/* --- Cryptography --- */
	void (*sign)(void *ctx, const struct gn_packet *pkt, uint8_t signature[GN_SIGNATURE_SIZE]);
	/* Encrypt the payload for pkt->dst into `out`, which may be where it
	 * already is and has room for GN_TAG_SIZE more. `is_signed` says whether
	 * a signature will follow. False if we do not have a key for pkt->dst. */
	bool (*seal)(void *ctx, const struct gn_packet *pkt, bool is_signed, uint8_t *out);
	/* The reverse, for a packet to us. */
	bool (*open)(void *ctx, const struct gn_packet *pkt, uint8_t *out);

	/* --- Storage --- */
	bool (*store)(void *ctx, const struct gn_message *msg, const uint8_t *text);
	bool (*load)(void *ctx, uint32_t seq, uint8_t *text);
	void (*store_age)(void *ctx, uint32_t seq, uint32_t age);
	/* The first number not to be used after a reboot. False if that could not
	 * be stored: nothing of ours is sent until it is, because a number that is
	 * used twice gives away what it encrypts. */
	bool (*store_seq)(void *ctx, uint32_t seq);
	void (*store_introduced)(void *ctx);

	/* --- The user --- */
	/* A message, broadcast or game packet has arrived. `pkt` holds its text,
	 * without key or encryption, and is only valid during the call. Keep it
	 * where a power cut cannot reach it before returning true. Otherwise the
	 * message is not acknowledged, and comes again. */
	bool (*deliver)(void *ctx, const struct gn_packet *pkt, enum gn_trust trust);
	/* A message of ours was acknowledged, or given up. Erase it. */
	void (*settled)(void *ctx, uint32_t seq, bool acknowledged);
};

struct gn_node_config {
	struct gn_addr address;
	uint8_t public_key[GN_KEY_SIZE];
	uint8_t hash_key[GN_SIPHASH_KEY_SIZE]; /* random, new at every boot */
	uint32_t seq;                          /* the last store_seq(), or 1 */
	bool introduced;                       /* was store_introduced() ever called? */
	struct gn_node_callbacks cb;
};

/* The rest of this file down to the functions is private to node.c. */

/* A ring: a new entry takes the place of the one added first. */
struct gn_ring {
	uint8_t next;
	uint8_t count;
};

struct gn_recent { /* a packet that was on the air lately */
	uint64_t name;
	uint32_t acted_on;              /* if ACTED_ON */
	uint32_t on_air[GN_INTERFACES]; /* if ON_AIR << interface */
	uint8_t equal_copies[GN_INTERFACES];
	uint8_t flags;
};

struct gn_tried { /* a route trusted with a packet, and when */
	struct gn_path path;
	int64_t at;
	bool any;
};

struct gn_delivered {
	uint64_t name;
	struct gn_tried ack;
};

struct gn_noted {
	struct gn_addr addr;
	uint32_t at;
};

struct gn_notes {
	struct gn_ring ring;
	struct gn_noted note[GN_MAX_NOTED];
};

struct gn_held { /* waiting for its sender's key */
	int64_t since;
	enum gn_interface iface;
	struct gn_addr src;
	uint8_t len;
	uint8_t data[GN_PACKET_MAX];
};

struct gn_question { /* an IDENT_REQ to send, unless somebody else asks first */
	int64_t since;
	int64_t at;
	enum gn_interface iface;
	struct gn_addr whom;
	uint8_t attempt; /* 0 if unused */
	bool relayed;
	bool compare; /* we have a key, but it does not fit */
};

struct gn_relay { /* a packet to be repeated */
	int64_t due[GN_INTERFACES]; /* GN_NEVER once done; free when all are */
	uint64_t name;
	enum gn_trust trust;
	struct gn_addr src;
	bool broadcast;
	uint8_t rank; /* what it matters, see relay_slot() */
	uint8_t came_by; /* interface */
	uint8_t len;
	uint8_t data[GN_PACKET_MAX];
};

struct gn_outgoing {
	int64_t added_at;
	int64_t retry_at;
	int64_t last_attempt;
	struct gn_tried tried;
	struct gn_addr dst;
	uint32_t seq;
	uint8_t type;
	uint8_t len;
	uint8_t tries; /* since we last heard from the destination */
	bool is_signed;
	bool asked_or_sent; /* at least once */
	bool last_was_routed;
};

struct gn_node {
	struct gn_node_config cfg;
	struct gn_router router;
	struct gn_quotas quotas;
	int64_t now; /* of the call in progress, for the router's callbacks */
	int64_t save_at;
	uint32_t seq;
	uint32_t seq_reserved;
	uint8_t attached;  /* bit per interface, up or not */
	uint8_t up;        /* bit per interface */
	uint8_t announced; /* bit per interface: our key has gone out on it */
	bool introduced;
	bool muted; /* store_seq() failed */
	bool met_somebody;
	struct gn_addr met;

	struct gn_ring recent_ring;
	struct gn_recent recent[GN_MAX_RECENT];
	struct gn_ring delivered_ring;
	struct gn_delivered delivered[GN_MAX_DELIVERED];
	struct gn_notes asked;     /* last IDENT_REQ for this address, ours or not */
	struct gn_notes ident_to;  /* our last IDENT to this address */
	struct gn_notes compared;
	int64_t ident_at[GN_INTERFACES];
	struct gn_question questions[GN_MAX_QUESTIONS];
	uint8_t held_count;
	struct gn_held held[GN_MAX_HELD];
	struct gn_relay relays[GN_MAX_RELAYS];
	uint8_t outbox_count;
	struct gn_outgoing outbox[GN_MAX_OUTBOX]; /* oldest first */
	uint8_t tx[GN_PACKET_MAX]; /* our own packets are put together here */
};

void gn_node_init(struct gn_node *n, const struct gn_node_config *cfg, int64_t now);
void gn_node_attach(struct gn_node *n, enum gn_interface iface, uint8_t hop_cost, int64_t now);

/* The link is gone, or back; attached ones start as up. A Terminal has GN_LINK
 * up or GN_MESH, not both: while its Adapter answers, that one does the work
 * (docs/channels.md C5). */
void gn_node_switch(struct gn_node *n, enum gn_interface iface, bool up, int64_t now);
/* We switch it off ourselves: transmit() gets a goodbye, which still has to go out. */
void gn_node_leave(struct gn_node *n, enum gn_interface iface, int64_t now);

/* A message that store() kept and settled() has not erased. Oldest first. */
bool gn_node_resume(struct gn_node *n, const struct gn_message *msg, int64_t now);

/* Do what is due, and when to come back at the latest. The latter changes with
 * every other call. */
void gn_node_run(struct gn_node *n, int64_t now);
int64_t gn_node_next(const struct gn_node *n);

/* LEN to CRC16 of what arrived. `data` is changed. */
void gn_node_receive(struct gn_node *n, enum gn_interface iface, uint8_t *data, size_t len, int64_t now);

/* Send `text` to `dst` and keep trying for seven days. MSG and APP_DATA are
 * encrypted. A signature costs 64 bytes, and gets a message past nodes that are
 * short of airtime for packets they cannot attribute. Returns 0 and the number
 * that settled() will name, or an error. */
int gn_node_send(struct gn_node *n, struct gn_addr dst, enum gn_type type, const uint8_t *text, size_t len,
		 bool is_signed, uint32_t *seq, int64_t now);

/* To everyone, once: nobody acknowledges it. Returns 0 or an error. */
/* Without a text it only says that we are here; nobody is shown that. */
int gn_node_broadcast(struct gn_node *n, const uint8_t *text, size_t len, int64_t now);

/* For the driver, see transmit(). */
bool gn_node_still_wanted(const struct gn_node *n, enum gn_interface iface, struct gn_claim claim, int64_t now);

#endif
