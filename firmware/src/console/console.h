/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The ESP32-C3's side of the UART in a Terminal (docs/console.md): it answers
 * for the node, the inbox and the pairing, and says when there is news. The other
 * side is screen.h. Plain C99, no RTOS, no allocation.
 *
 * Call gn_console_push() with every byte that arrives, and then
 * gn_console_run(). A request is dealt with inside the former, which can take as
 * long as an elliptic curve multiplication and erasing a sector.
 */
#ifndef GRIDNET_CONSOLE_H
#define GRIDNET_CONSOLE_H

#include "../inbox/inbox.h"
#include "../node/node.h"
#include "../pairing/pairing.h"
#include "found.h"
#include "wire.h"
#include "wireless.h"

struct gn_console_config {
	struct gn_node *node;
	struct gn_auth *auth;
	struct gn_storage *storage;
	struct gn_inbox *inbox;
	struct gn_wireless *wireless;
	void *ctx;
	/* To the UART. May drop what it has no room for. */
	void (*write)(void *ctx, const uint8_t *data, size_t len);
	/* A pairing frame to the mesh radio, and the hardware's randomness. */
	void (*send_pairing)(void *ctx, const uint8_t *frame, size_t len);
	void (*random)(void *ctx, uint8_t *out, size_t len);
	/* We are paired with this Adapter, and that is stored: join its Wi-Fi. */
	void (*paired)(void *ctx, const struct gn_pairing_link *link);
	/* The address has changed. Reboot once the answer has gone out. */
	void (*restart)(void *ctx);
};

/* Private to console.c. */
struct gn_console {
	struct gn_console_config cfg;
	struct gn_terminal terminal;
	int64_t now;
	int64_t news_at;
	bool greeted;
	uint8_t news;
	uint8_t outcomes;
	struct {
		uint32_t seq;
		bool acknowledged;
	} outcome[GN_MAX_OUTBOX]; /* not told yet, oldest first */
	bool impersonated;
	uint8_t impostor[GN_KEY_SIZE];
	uint8_t step; /* enum gn_pairing_step */
	int8_t strength; /* of the pairing frame being dealt with */
	struct gn_found_list found;
	bool keys_watched; /* somebody looks at how the pairing of a keyboard goes */
	uint8_t last;     /* number of the request answered last; 0 if none */
	uint8_t last_kind;
	uint8_t answer_len;
	uint8_t answer[GN_WIRE_MAX + 2];
	struct gn_line line;
};

/* After gn_auth_init() and gn_node_init(). As long as the address is 0.0.0.0,
 * the node must not be running; the user has yet to choose one. */
void gn_console_init(struct gn_console *c, const struct gn_console_config *cfg, int64_t now);

void gn_console_push(struct gn_console *c, uint8_t byte, int64_t now);
/* Do what is due, and when to come back at the latest. The latter changes with
 * every other call. */
void gn_console_run(struct gn_console *c, int64_t now);
int64_t gn_console_next(const struct gn_console *c);

/* A frame that begins with GN_PAIRING_MAGIC, and how strong it was in dBm. */
void gn_console_pairing(struct gn_console *c, const uint8_t *frame, size_t len, int8_t strength, int64_t now);
/* An interface went up or down, or something else GN_STATUS tells. */
void gn_console_changed(struct gn_console *c);

/* struct gn_wireless_host */
void gn_console_key(struct gn_console *c, uint32_t key, bool repeated);
void gn_console_keys_changed(struct gn_console *c);

/* Callbacks for the others. `console` is a struct gn_console. */

/* struct gn_inbox */
void gn_console_arrived(void *console, const struct gn_packet *pkt, enum gn_trust trust, uint32_t id);
/* struct gn_node_callbacks. This one erases the message from the storage, but
 * only once the user has been told: after a power cut before that it is sent
 * again, under the same number, and settled again. */
void gn_console_settled(void *console, uint32_t seq, bool acknowledged);
/* struct gn_auth_callbacks */
void gn_console_conflict(void *console, struct gn_addr addr, const uint8_t *known, const uint8_t *offered);

/* What two people compare to know that `key` is that of `addr`: six numbers from
 * 0 to 9999, as big-endian pairs of bytes. */
void gn_console_fingerprint(struct gn_addr addr, const uint8_t key[GN_KEY_SIZE], uint8_t out[GN_FINGERPRINT_SIZE]);

#endif
