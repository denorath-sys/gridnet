/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Who sent this, and is it new? Everything that needs a key: signatures,
 * encryption, the keys of others and what they have sent so far. The rules are
 * in docs/threat-model.md (D1-D10); the reference is auth.py in
 * tools/protocol-sim, and firmware/tests holds this to it.
 *
 * Belongs on the ESP32-C3, and the private key never leaves it (D5). Plain
 * C99, no RTOS, no allocation. The cryptography is Monocypher's.
 *
 *     gn_auth_init(&a, address, seed, &callbacks);
 *     for each peer in flash: gn_auth_load_peer(&a, slot, &record), then
 *             gn_auth_load_delivered(&a, slot, seq) for each of its numbers;
 *     gn_auth_load_week(&a, hours);
 *     every hour: gn_auth_tick(&a);
 *
 * The functions from gn_auth_judge() on are what struct gn_node_callbacks asks
 * for, with a struct gn_auth as ctx.
 */
#ifndef GRIDNET_AUTH_H
#define GRIDNET_AUTH_H

#include "../protocol/packet.h"
#include "../protocol/trust.h"

#define GN_SEED_SIZE 32

#define GN_MAX_PEERS 256
#define GN_MAX_PEERS_FOR_PRESENCE 192 /* the rest is for those who have something to say */
#define GN_MAX_DELIVERED_NUMBERS 1024 /* of all senders together */
#define GN_MAX_CONFLICTS 8
#define GN_MAX_PAIR_KEYS 8
#define GN_REPLAY_WINDOW 256
#define GN_ACQUAINTED_AFTER 24    /* hours in which it was heard */
#define GN_MESSAGE_LIFETIME_H 168 /* a sender gives up after this */
/* Keys written to flash as they come. Anybody can invent keys, and more than
 * these have to wait for the next hour, or they could wear the flash out. */
#define GN_PINS_STORED_AT_ONCE 32

/* Each message kept is a write to flash, which lasts for so many. How many to
 * take at once, and how many more per hour: from each acquaintance, and from all
 * strangers together. */
#define GN_MESSAGES_KNOWN 500
#define GN_MESSAGES_KNOWN_PER_HOUR 120
#define GN_MESSAGES_STRANGERS 300
#define GN_MESSAGES_STRANGERS_PER_HOUR 240

/* A peer as it is kept in flash. */
struct gn_peer_record {
	struct gn_addr addr;
	uint8_t key[GN_KEY_SIZE];
	uint32_t highest; /* the highest number seen, if `seen` */
	uint32_t floor;
	uint32_t mark;
	uint8_t hours;
	bool seen;
};

struct gn_auth_callbacks {
	void *ctx;
	/* Replace what is kept in `slot`, numbers included, by `rec` and the
	 * numbers gn_auth_delivered() lists. For the hourly ones, and after a
	 * new key. */
	void (*store_peer)(void *ctx, uint8_t slot, const struct gn_peer_record *rec);
	/* Add a number to `slot`. */
	void (*store_delivered)(void *ctx, uint8_t slot, uint32_t seq);
	void (*store_week)(void *ctx, uint8_t hours);
	/* Somebody signs as `addr` with another key than the one we know. Ask
	 * the user, and call gn_auth_accept() with `offered` if they say so. If
	 * `addr` is our own address, there are two of us. */
	void (*conflict)(void *ctx, struct gn_addr addr, const uint8_t *known, const uint8_t *offered);
};

/* Private to auth.c from here to the functions. */

struct gn_peer {
	struct gn_peer_record rec; /* free if there is no USED in flags */
	uint32_t order;            /* of pinning */
	uint32_t window[GN_REPLAY_WINDOW / 32]; /* bit 0 is rec.highest, bit 1 the one before */
	uint16_t messages;         /* entries in `number` */
	uint16_t taken;            /* of GN_MESSAGES_KNOWN */
	uint8_t flags;
};

struct gn_pair_key {
	uint8_t peer[GN_KEY_SIZE]; /* whose */
	uint8_t key[GN_KEY_SIZE];
	enum { GN_PAIR_FREE, GN_PAIR_GOOD, GN_PAIR_REFUSED } state;
};

struct gn_auth {
	struct gn_auth_callbacks cb;
	struct gn_addr address;
	uint8_t secret[64]; /* the seed, then the public key */
	uint8_t exchange[32]; /* the same secret for X25519 */
	struct gn_peer peer[GN_MAX_PEERS];
	uint32_t next_order;
	uint32_t number[GN_MAX_DELIVERED_NUMBERS];
	uint8_t number_of[GN_MAX_DELIVERED_NUMBERS]; /* slot */
	uint16_t numbers;
	uint16_t taken_by_strangers; /* of GN_MESSAGES_STRANGERS */
	uint8_t week_hours;
	uint8_t pins_left; /* see GN_PINS_STORED_AT_ONCE */
	uint8_t next_pair;
	uint8_t conflicts;
	struct {
		struct gn_addr addr;
		uint8_t key[GN_KEY_SIZE];
	} conflict[GN_MAX_CONFLICTS]; /* oldest first */
	struct gn_pair_key pair[GN_MAX_PAIR_KEYS];
	uint8_t scratch[GN_PAYLOAD_MAX];
};

/* `seed` is what makes this device itself: 32 bytes from a hardware random
 * number generator, made once and kept. Wiping the caller's copy is up to the
 * caller. */
void gn_auth_init(struct gn_auth *a, struct gn_addr address, const uint8_t seed[GN_SEED_SIZE],
		  const struct gn_auth_callbacks *cb);
void gn_auth_load_peer(struct gn_auth *a, uint8_t slot, const struct gn_peer_record *rec);
void gn_auth_load_delivered(struct gn_auth *a, uint8_t slot, uint32_t seq);
void gn_auth_load_week(struct gn_auth *a, uint8_t hours);

/* The numbers to be stored with the peer in `slot`: start with *at = 0, until
 * it returns false. May be called from store_peer(). */
bool gn_auth_delivered(const struct gn_auth *a, uint8_t slot, size_t *at, uint32_t *seq);

const uint8_t *gn_auth_public_key(const struct gn_auth *a);

/* Every hour of uptime. */
void gn_auth_tick(struct gn_auth *a);

/* The key we have for `addr`, or NULL. */
const uint8_t *gn_auth_key(struct gn_auth *a, struct gn_addr addr);

/* The conflicts nobody has decided on, by index, until it returns false. */
bool gn_auth_conflict(struct gn_auth *a, size_t index, struct gn_addr *addr, const uint8_t **known,
		      const uint8_t **offered);

/* The user says that `key` is right, the one they were shown. False if there is
 * no such address any more. */
bool gn_auth_accept(struct gn_auth *a, struct gn_addr addr, const uint8_t key[GN_KEY_SIZE]);

/* The user has paired us with `addr`, so nobody has to be asked: it has this key
 * and is an acquaintance from the start. False if there is no room, because we
 * have GN_MAX_PEERS acquaintances. */
bool gn_auth_meet(struct gn_auth *a, struct gn_addr addr, const uint8_t key[GN_KEY_SIZE]);

/* See struct gn_node_callbacks. `auth` is a struct gn_auth. */
enum gn_trust gn_auth_judge(void *auth, const struct gn_packet *pkt);
bool gn_auth_impersonates_us(void *auth, const struct gn_packet *pkt);
bool gn_auth_has_conflict(void *auth, struct gn_addr addr);
enum gn_freshness gn_auth_freshness(void *auth, const struct gn_packet *pkt);
enum gn_freshness gn_auth_message_freshness(void *auth, const struct gn_packet *pkt);
void gn_auth_message_kept(void *auth, const struct gn_packet *pkt);
/* May one more broadcast from `addr` be written to flash? It counts like a
 * message. */
bool gn_auth_take_broadcast(struct gn_auth *a, struct gn_addr addr);
bool gn_auth_knows_key(void *auth, struct gn_addr addr);
bool gn_auth_is_acquaintance(void *auth, struct gn_addr addr);
void gn_auth_sign(void *auth, const struct gn_packet *pkt, uint8_t signature[GN_SIGNATURE_SIZE]);
bool gn_auth_seal(void *auth, const struct gn_packet *pkt, bool is_signed, uint8_t *out);
bool gn_auth_open(void *auth, const struct gn_packet *pkt, uint8_t *out);

#endif
