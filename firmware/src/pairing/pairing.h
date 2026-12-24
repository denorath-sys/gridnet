/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * How a Terminal and its Adapter get to know each other (docs/pairing.md; the
 * reference is pairing.py in tools/protocol-sim). An Adapter can be paired with
 * for some minutes after it gets power. Its light then flashes a code, which the
 * user types into the Terminal.
 *
 * The frames go over the mesh radio, broadcast. They are not GRIDNET packets:
 * those never begin like GN_PAIRING_MAGIC. Time is milliseconds since boot.
 * Plain C99, no RTOS, no allocation. Answering a frame takes up to three X25519
 * multiplications.
 *
 * Afterwards both sides call gn_auth_meet() with the other's address and key,
 * and store the rest with gn_storage_set_links().
 */
#ifndef GRIDNET_PAIRING_H
#define GRIDNET_PAIRING_H

#include "../protocol/packet.h"
#include "../protocol/trust.h"

#define GN_PAIRING_MAGIC "GNP1"
#define GN_PAIRING_ID_SIZE 8
#define GN_PAIRING_NONCE_SIZE 16
#define GN_PAIRING_FRAME_MAX 89
#define GN_WIFI_KEY_SIZE 16
#define GN_PAIRING_CODE_LENGTH 4 /* digits from 1 to 6 */
#define GN_MAX_LINKS 4           /* Adapters a Terminal remembers */

/* What a Terminal keeps about an Adapter, and an Adapter about itself. */
struct gn_pairing_link {
	struct gn_addr address;
	uint8_t key[GN_KEY_SIZE];
	uint8_t wifi[GN_WIFI_KEY_SIZE];
};

/* The name and passphrase of the Adapter's Wi-Fi, as text. */
void gn_pairing_wifi(const struct gn_pairing_link *link, char name[17], char passphrase[33]);

/* Newest last. An Adapter that is known already is replaced, or else the oldest
 * if there are too many. Returns the new count. */
size_t gn_pairing_add_link(struct gn_pairing_link links[GN_MAX_LINKS], size_t count,
			   const struct gn_pairing_link *link);

/* A Terminal can have several, and each needs an address of its own: `number` is 0-3. */
struct gn_addr gn_pairing_adapter_address(struct gn_addr terminal, uint8_t number);
/* For the next Adapter: one whose address none of the others has. If there is none, that of the
 * oldest, which has to go. */
uint8_t gn_pairing_free_number(struct gn_addr terminal, const struct gn_pairing_link *links, size_t count);

/* Private to pairing.c from here to the next comment like this. */

struct gn_pairing_session {
	uint8_t waits_for; /* a kind of frame, or 0 */
	uint8_t id[GN_PAIRING_ID_SIZE];
	uint8_t nonce[2 * GN_PAIRING_NONCE_SIZE]; /* the Terminal's, the Adapter's */
	uint8_t secret[32];
	uint8_t point[32]; /* our own; in the Adapter, the Terminal's */
	uint8_t seal[2][32]; /* for what the Terminal says, and the Adapter */
	uint8_t len;
	uint8_t frame[GN_PAIRING_FRAME_MAX]; /* to be sent, again if need be */
};

/* ------------------------------- the Adapter ------------------------------ */

struct gn_adapter_callbacks {
	void *ctx;
	void (*send)(void *ctx, const uint8_t *frame, size_t len);
	/* From the hardware generator, with the radio on. */
	void (*random)(void *ctx, uint8_t *out, size_t len);
	/* Store `own`, and meet the Terminal. False if that failed. */
	bool (*keep)(void *ctx, const struct gn_pairing_link *own, struct gn_addr terminal,
		     const uint8_t key[GN_KEY_SIZE]);
};

enum gn_light {
	GN_LIGHT_FREE, /* nothing to show, whatever else it is used for */
	GN_LIGHT_OFF,
	GN_LIGHT_ON,
};

struct gn_adapter {
	struct gn_adapter_callbacks cb;
	struct gn_pairing_link own;
	bool owned;
	uint8_t id[GN_PAIRING_ID_SIZE];
	uint8_t tries;
	uint8_t code[GN_PAIRING_CODE_LENGTH];
	int64_t closes_at;
	int64_t shown_at;
	struct gn_pairing_session s;
};

/* After getting power. `own` is what keep() stored, or NULL. */
void gn_adapter_init(struct gn_adapter *a, const uint8_t key[GN_KEY_SIZE], const struct gn_pairing_link *own,
		     const struct gn_adapter_callbacks *cb, int64_t now);
void gn_adapter_receive(struct gn_adapter *a, const uint8_t *frame, size_t len, int64_t now);
/* Ask every 50 ms or so. */
enum gn_light gn_adapter_light(struct gn_adapter *a, int64_t now);

/* ------------------------------ the Terminal ------------------------------ */

enum gn_pairing_result {
	GN_CODE_WANTED, /* the light is flashing; call gn_terminal_enter() */
	GN_PAIRED,      /* with `link` */
	GN_WRONG_CODE,  /* gn_terminal_choose() again for a new one */
	GN_NO_ANSWER,
};

struct gn_terminal_callbacks {
	void *ctx;
	void (*send)(void *ctx, const uint8_t *frame, size_t len);
	void (*random)(void *ctx, uint8_t *out, size_t len);
	/* Whenever an Adapter answers. The strongest signal is most likely the
	 * right one, and if the light does not flash after choosing it, it was
	 * not. `owned`: somebody is paired with it already. */
	void (*found)(void *ctx, const uint8_t id[GN_PAIRING_ID_SIZE], bool owned);
	/* `link` is NULL unless GN_PAIRED. */
	void (*result)(void *ctx, enum gn_pairing_result result, const struct gn_pairing_link *link);
};

struct gn_terminal {
	struct gn_terminal_callbacks cb;
	struct gn_addr address;
	uint8_t key[GN_KEY_SIZE];
	bool take_over;
	uint8_t number;
	uint8_t left;
	int64_t send_at;
	struct gn_pairing_session s;
};

/* Not from inside a callback, except that found() may choose and result() may
 * do anything. */
void gn_terminal_init(struct gn_terminal *t, struct gn_addr address, const uint8_t key[GN_KEY_SIZE],
		      const struct gn_terminal_callbacks *cb);
/* Look for Adapters until told otherwise. */
void gn_terminal_seek(struct gn_terminal *t, int64_t now);
/* `take_over`: whoever was paired with it before no longer is. `number`: see
 * gn_pairing_free_number(). */
void gn_terminal_choose(struct gn_terminal *t, const uint8_t id[GN_PAIRING_ID_SIZE], bool take_over, uint8_t number,
			int64_t now);
/* `code` is text. False if that cannot be a code, or none is wanted. */
bool gn_terminal_enter(struct gn_terminal *t, const char *code, int64_t now);
void gn_terminal_stop(struct gn_terminal *t);
void gn_terminal_receive(struct gn_terminal *t, const uint8_t *frame, size_t len, int64_t now);
/* Do what is due, and when to come back at the latest; INT64_MAX for never. */
void gn_terminal_run(struct gn_terminal *t, int64_t now);
int64_t gn_terminal_next(const struct gn_terminal *t);

/* ---------------------------------- CPace --------------------------------- */

/* draft-irtf-cfrg-cpace, X25519 and SHA-512. Here for the tests. No input is
 * longer than 127 bytes. */
void gn_cpace_generator(uint8_t g[32], const uint8_t *password, size_t password_len, const uint8_t *channel,
			size_t channel_len, const uint8_t *sid, size_t sid_len);
/* False if `theirs` is one of the points that lead to the same key whatever the
 * secret. */
bool gn_cpace_key(uint8_t isk[64], const uint8_t *sid, size_t sid_len, const uint8_t secret[32],
		  const uint8_t theirs[32], const uint8_t ya[32], const uint8_t yb[32], const uint8_t *ad_a,
		  size_t ad_a_len, const uint8_t *ad_b, size_t ad_b_len);

#endif
