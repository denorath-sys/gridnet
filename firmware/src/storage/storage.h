/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * What must survive a power cut, in a partition of a NOR flash: who we are, the
 * keys of others and what they have sent, our own messages until they are
 * acknowledged, those of others until the user has them, and the numbers we have
 * used. It is what struct
 * gn_auth_callbacks and struct gn_node_callbacks ask to be stored.
 *
 * A log: records are only ever added, and the oldest sector is freed by copying
 * what is still valid in it to the front. So all sectors wear alike, and a power
 * cut at any moment loses at most what was being written: every function that
 * returned true before it still holds after it. docs/firmware-arch.md, "Node
 * Storage", has the format.
 *
 * Plain C99, no RTOS, no allocation. One task owns a struct gn_storage.
 *
 *     gn_storage_mount(&s, &flash);
 *     if (!gn_storage_identity(&s, &address, seed)) {
 *             a new device: make them up, and gn_storage_set_identity(). An
 *             Adapter gets its address by pairing, and is 0.0.0.0 until then;
 *     }
 *     gn_auth_init(&auth, ...);
 *     gn_storage_load_auth(&s, &auth);
 *     gn_storage_load_config(&s, &config);
 *     gn_node_init(&node, &config, now);
 *     gn_storage_resume(&s, &node, now);
 */
#ifndef GRIDNET_STORAGE_H
#define GRIDNET_STORAGE_H

#include "../auth/auth.h"
#include "../node/node.h"
#include "../pairing/pairing.h"

#define GN_SECTOR_SIZE 4096
/* Everything at its fullest takes 19 or 20, four are kept free, and a few may be
 * broken. The more there are, the less often each is erased. */
#define GN_STORAGE_SECTORS_MIN 28
#define GN_STORAGE_SECTORS 64 /* recommended: 256 KB */
#define GN_WRITE_ALIGN 4

#define GN_RECORD_HEADER 6
/* Game packets are not encrypted, so their text can fill the packet. */
#define GN_RECORD_MAX (GN_RECORD_HEADER + 18 + GN_PAYLOAD_MAX + 2)

#define GN_MAX_KEPT 128 /* see ../inbox/inbox.h */

/* The partition. Addresses start at 0 in it. False if the chip reports an
 * error. */
struct gn_flash {
	void *ctx;
	uint32_t sectors;
	bool (*read)(void *ctx, uint32_t addr, void *data, size_t len);
	/* Set a whole sector to 0xFF. */
	bool (*erase)(void *ctx, uint32_t sector);
	/* `addr` and `len` are multiples of GN_WRITE_ALIGN, and no byte is
	 * programmed twice between erasures. May cross pages, but no sector. */
	bool (*program)(void *ctx, uint32_t addr, const void *data, size_t len);
};

/* A message somebody sent us. */
struct gn_kept_message {
	uint32_t id;   /* only ever grows, from 1 */
	uint32_t hour; /* of our uptime, reboots included, when it arrived */
	struct gn_addr src;
	uint32_t seq;
	uint8_t type;
	uint8_t len; /* of the text */
	enum gn_trust trust;
	bool known; /* from an acquaintance, when it arrived */
};

/* Private to storage.c from here to the functions, except `kept` and `message`. */

struct gn_stored_peer {
	uint32_t at;         /* address of its record; 0 if there is none */
	uint32_t generation; /* its numbers carry the same one */
};

struct gn_stored_message {
	uint32_t at; /* 0 if free */
	uint32_t seq;
	uint32_t age;
};

struct gn_kept {
	uint32_t id; /* 0 if free */
	uint32_t at;
	struct gn_addr src;
	uint8_t type;
	bool known;
};

struct gn_storage {
	struct gn_flash flash;
	struct gn_auth *auth;
	uint32_t oldest, newest; /* sectors by number of use; n is in place n % sectors */
	uint32_t end;            /* of what is written in the newest; its size if closed */
	uint32_t generation;     /* the highest used */
	uint32_t writing;        /* generation of a peer whose record is not complete yet */
	uint32_t identity_at;
	uint32_t links_at;
	uint32_t seq;
	uint8_t week_hours;
	bool introduced;
	uint32_t hours;
	uint32_t last_id;
	struct gn_kept kept[GN_MAX_KEPT]; /* for inbox.c to look at; in no order */
	struct gn_stored_peer peer[GN_MAX_PEERS];
	struct gn_stored_message message[GN_MAX_OUTBOX]; /* for console.c to look at; in no order */
	uint8_t out[GN_RECORD_MAX]; /* being written */
	uint8_t in[GN_RECORD_MAX];  /* being read */
};

/* False if the flash cannot be read or has too few sectors. An empty one, or one
 * with something else on it, is fine: it holds nothing yet. */
bool gn_storage_mount(struct gn_storage *s, const struct gn_flash *flash);

/* False if there is none. */
bool gn_storage_identity(struct gn_storage *s, struct gn_addr *address, uint8_t seed[GN_SEED_SIZE]);
bool gn_storage_set_identity(struct gn_storage *s, struct gn_addr address, const uint8_t seed[GN_SEED_SIZE]);

/* Whom we are paired with (../pairing/pairing.h): a Terminal's Adapters, or an
 * Adapter's own entry. Returns how many. Setting replaces them all. */
size_t gn_storage_links(struct gn_storage *s, struct gn_pairing_link links[GN_MAX_LINKS]);
bool gn_storage_set_links(struct gn_storage *s, const struct gn_pairing_link *links, size_t count);

/* After gn_auth_init(). `a` is needed again whenever a peer is stored. */
void gn_storage_load_auth(struct gn_storage *s, struct gn_auth *a);
/* Fill in `seq` and `introduced`. */
void gn_storage_load_config(const struct gn_storage *s, struct gn_node_config *cfg);
/* The messages still to be delivered, after gn_node_attach(). */
void gn_storage_resume(struct gn_storage *s, struct gn_node *n, int64_t now);

/* Add a message; `id` and `hour` are filled in. False if that failed, or if there
 * are GN_MAX_KEPT. */
bool gn_storage_keep(struct gn_storage *s, struct gn_kept_message *msg, const uint8_t *text);
/* False if there is none with this `id`. `text` has room for GN_PAYLOAD_MAX. */
bool gn_storage_kept(struct gn_storage *s, uint32_t id, struct gn_kept_message *msg, uint8_t *text);
bool gn_storage_drop(struct gn_storage *s, uint32_t id);

/* See struct gn_auth_callbacks. `storage` is a struct gn_storage. */
void gn_storage_store_peer(void *storage, uint8_t slot, const struct gn_peer_record *rec);
void gn_storage_store_delivered(void *storage, uint8_t slot, uint32_t seq);
/* Also counts the hours, so once for each. */
void gn_storage_store_week(void *storage, uint8_t hours);

/* See struct gn_node_callbacks. */
bool gn_storage_store(void *storage, const struct gn_message *msg, const uint8_t *text);
bool gn_storage_load(void *storage, uint32_t seq, uint8_t *text);
/* Whatever is in s->message[index]. `text` has room for GN_PAYLOAD_MAX, or is
 * NULL. */
bool gn_storage_message(struct gn_storage *s, size_t index, struct gn_message *msg, uint8_t *text);
void gn_storage_store_age(void *storage, uint32_t seq, uint32_t age);
bool gn_storage_store_seq(void *storage, uint32_t seq);
void gn_storage_store_introduced(void *storage);
/* We are about to get another address: send everybody our key again, so that
 * whoever has that address already will notice. */
bool gn_storage_introduce_again(struct gn_storage *s);
void gn_storage_settled(void *storage, uint32_t seq);

#endif
