/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The main processor's side of the UART in a Terminal (docs/console.md): asks
 * the ESP32-C3, one thing at a time, until it answers. Needs no cryptography and
 * under 1 KB of RAM. Plain C99, no RTOS, no allocation; time is milliseconds
 * since boot.
 *
 *     gn_screen_send(&s, last_seq, dst, GN_MSG, false, text, len, now);
 *     ...
 *     static void on_answer(void *ctx, const struct gn_reply *r)
 *     {
 *             if (r->kind == GN_SEND && r->status == GN_OK) { r->is.seq ... }
 *     }
 *
 * What survives a power cut on either side without loss or repetition:
 *
 *  - Fetch a message, store it, and only then remove it. If one is offered that
 *    is stored already, with the same id, src and seq, just remove it.
 *  - Store a message to be sent, send it, and store the number it got. After a
 *    reboot, first send those without a number again. `after` is always the
 *    highest number stored; that is how the other side recognises them.
 *  - Ask for an outcome, store it, and only then say gn_screen_told().
 */
#ifndef GRIDNET_SCREEN_H
#define GRIDNET_SCREEN_H

#include "../protocol/packet.h"
#include "../protocol/trust.h"
#include "wire.h"

#define GN_SCREEN_FOUND 8

struct gn_status {
	struct gn_addr address; /* 0.0.0.0: gn_screen_set_address() first */
	struct {
		uint8_t state; /* 0: there is none; 1: down; 2: up */
		uint8_t neighbours;
	} iface[3]; /* powerline, mesh, link to the Adapter */
	uint8_t waiting; /* of our messages, for an acknowledgement */
	uint8_t mail;    /* messages to be fetched */
	uint8_t adapters; /* that we are paired with */
};

struct gn_mail {
	uint32_t id;
	struct gn_addr src;
	uint32_t seq;
	uint8_t type; /* enum gn_type */
	enum gn_trust trust;
	bool known;    /* from an acquaintance */
	uint16_t hours; /* it has been there, at least */
	const uint8_t *text;
	uint8_t len;
};

struct gn_peer_view {
	uint8_t cost; /* 0: no way there is known, which does not mean that there is none */
	uint8_t iface;
	bool acquaintance;
	bool conflict;
	const uint8_t *fingerprint; /* NULL if we do not have its key */
};

struct gn_conflict_view {
	struct gn_addr addr; /* our own: somebody else uses it, and one has to change */
	const uint8_t *known; /* fingerprints */
	const uint8_t *offered;
	const uint8_t *key; /* for gn_screen_accept() */
};

struct gn_pairing_view {
	enum gn_pairing_step step;
	uint8_t count;
	struct {
		const uint8_t *id;
		bool owned;
		int8_t strength; /* dBm */
	} found[GN_SCREEN_FOUND]; /* strongest first */
};

struct gn_keys_view {
	enum gn_keys_step step;
	uint32_t code; /* six digits, if GN_KEYS_CODE */
	uint8_t count;
	struct {
		const uint8_t *id;
		int8_t strength;
	} found[GN_SCREEN_FOUND];
};

/* Pointers in it are valid during the callback. */
struct gn_reply {
	enum gn_wire_kind kind; /* of the request */
	enum gn_wire_status status; /* `is` is valid only if GN_OK */
	union {
		struct gn_status status;
		struct gn_mail mail;
		uint32_t seq; /* GN_SEND */
		struct {
			uint32_t seq;
			bool acknowledged; /* or else given up */
		} outcome;
		struct gn_peer_view peer;
		struct gn_conflict_view conflict;
		struct gn_pairing_view pairing;
		struct gn_keys_view keys;
	} is;
};

/* All may ask the next question. */
struct gn_screen_callbacks {
	void *ctx;
	/* To the UART. May drop what it has no room for. */
	void (*write)(void *ctx, const uint8_t *data, size_t len);
	void (*reply)(void *ctx, const struct gn_reply *r);
	/* A set of enum gn_news. It comes every second until asked about. */
	void (*news)(void *ctx, uint8_t news);
	/* A game packet, or a broadcast there was no room for. */
	void (*live)(void *ctx, struct gn_addr src, uint8_t type, enum gn_trust trust, const uint8_t *text,
		     size_t len);
	/* On the Bluetooth keyboard: a character or an enum gn_key. `repeated`: it is still down. */
	void (*key)(void *ctx, uint32_t key, bool repeated);
	/* The other side does not answer, or does again. We go on trying. The
	 * board can restart it: see "When the ESP32-C3 hangs" in docs/console.md. */
	void (*silent)(void *ctx, bool silent);
	/* It speaks another version, so nothing can be asked. */
	void (*mismatch)(void *ctx, uint8_t version);
};

/* Private to screen.c. */
struct gn_screen {
	struct gn_screen_callbacks cb;
	bool greeted, busy, silent;
	uint8_t number; /* of the request */
	uint8_t tries;
	uint8_t len; /* of the request */
	int64_t again_at;
	uint8_t request[GN_WIRE_MAX + 2];
	struct gn_line line;
};

void gn_screen_init(struct gn_screen *s, const struct gn_screen_callbacks *cb, int64_t now);
void gn_screen_push(struct gn_screen *s, uint8_t byte, int64_t now);
/* Do what is due, and when to come back at the latest. */
void gn_screen_run(struct gn_screen *s, int64_t now);
int64_t gn_screen_next(const struct gn_screen *s);
/* Is there a question without an answer? */
bool gn_screen_busy(const struct gn_screen *s);

/* These return false, and do nothing, if there is, or if the text is too long
 * for the frame. */

/* GN_STATUS, GN_OUTCOME, GN_PAIR_SEEK, GN_PAIR_STOP, GN_PAIR_STATE, or one of GN_KEYS_*
 * but GN_KEYS_CHOOSE */
bool gn_screen_ask(struct gn_screen *s, enum gn_wire_kind kind, int64_t now);
/* The first message after number `after`. */
bool gn_screen_fetch(struct gn_screen *s, uint32_t after, int64_t now);
bool gn_screen_remove(struct gn_screen *s, uint32_t id, int64_t now);
/* `after`: the highest number any message of ours has got, 0 if none has. */
bool gn_screen_send(struct gn_screen *s, uint32_t after, struct gn_addr dst, enum gn_type type, bool is_signed,
		    const uint8_t *text, size_t len, int64_t now);
/* If the ESP32-C3 reboots at this moment, it may go out twice. */
bool gn_screen_broadcast(struct gn_screen *s, const uint8_t *text, size_t len, int64_t now);
bool gn_screen_told(struct gn_screen *s, uint32_t seq, int64_t now);
/* Also our own address, for the fingerprint to show others. */
bool gn_screen_peer(struct gn_screen *s, struct gn_addr addr, int64_t now);
/* From index 0 until there is none. */
bool gn_screen_conflict(struct gn_screen *s, uint8_t index, int64_t now);
bool gn_screen_accept(struct gn_screen *s, struct gn_addr addr, const uint8_t key[GN_KEY_SIZE], int64_t now);
bool gn_screen_set_address(struct gn_screen *s, struct gn_addr addr, int64_t now);
bool gn_screen_choose(struct gn_screen *s, const uint8_t id[8], bool take_over, int64_t now);
bool gn_screen_choose_keys(struct gn_screen *s, const uint8_t id[8], int64_t now);
bool gn_screen_enter(struct gn_screen *s, const char code[4], int64_t now);

#endif
