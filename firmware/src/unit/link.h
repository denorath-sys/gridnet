/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Is the link between a Terminal and its Adapter there? docs/channels.md C5: while it is, the
 * Adapter does the work and the Terminal's mesh is off. Both sides are in here. Plain C99; the
 * Wi-Fi driver is behind struct gn_link_host.
 *
 * Being associated is not believed alone. The Terminal says HELLO every few seconds and its
 * Adapter answers, so either notices when the other has gone or hangs. And it takes some seconds
 * to believe it either way, unless the Adapter itself says that it is about to go.
 */
#ifndef GRIDNET_LINK_H
#define GRIDNET_LINK_H

#include "../pairing/pairing.h"

#define GN_MAC_SIZE 6
#define GN_HELLO_SIZE 2
#define GN_MAX_STATIONS 8 /* Terminals that use an Adapter at the same time */

/* No packet and no pairing frame begins like these. */
extern const uint8_t gn_hello[GN_HELLO_SIZE];
extern const uint8_t gn_farewell[GN_HELLO_SIZE]; /* of an Adapter without mains */

struct gn_link_host {
	void *ctx;
	/* The Terminal: look for networks on our channel. Answered by gn_tether_found() for each and
	 * then gn_tether_scanned(). */
	void (*scan)(void *ctx);
	/* Leaves whatever it was in. Answered by gn_tether_joined() or gn_tether_lost(). */
	void (*join)(void *ctx, const char *name, const char *passphrase);
	void (*leave)(void *ctx);
	/* To the Adapter. */
	void (*send)(void *ctx, const uint8_t *data, size_t len);
	/* Whom we are paired with now. */
	size_t (*links)(void *ctx, struct gn_pairing_link links[GN_MAX_LINKS]);
};

struct gn_tether {
	struct gn_link_host host;
	enum { GN_TETHER_IDLE, GN_TETHER_SCANNING, GN_TETHER_JOINING, GN_TETHER_JOINED } state;
	bool up;
	bool answered; /* since we joined */
	int64_t at;    /* of the next step in this state */
	int64_t heard, hello_at;
	int64_t changing; /* since when it has not been what `up` says; INT64_MAX: it is */
	bool preferred;   /* `prefer` is the one the user has just paired us with */
	struct gn_addr prefer, tried;
	struct {
		struct gn_addr address;
		int64_t until;
	} shunned[GN_MAX_LINKS]; /* it did not let us in */
	size_t count;
	struct gn_pairing_link links[GN_MAX_LINKS];
	int8_t strength[GN_MAX_LINKS]; /* 0 if not found */
};

void gn_tether_init(struct gn_tether *t, const struct gn_link_host *host, int64_t now);
void gn_tether_run(struct gn_tether *t, int64_t now);
int64_t gn_tether_next(const struct gn_tether *t);
/* `strength` in dBm, so below 0. */
void gn_tether_found(struct gn_tether *t, const char *name, int8_t strength);
void gn_tether_scanned(struct gn_tether *t, int64_t now);
void gn_tether_joined(struct gn_tether *t, int64_t now);
void gn_tether_lost(struct gn_tether *t, int64_t now);
/* Anything came over the link. */
void gn_tether_heard(struct gn_tether *t, int64_t now);
/* The Adapter has said farewell: the link is down from now on. */
void gn_tether_farewell(struct gn_tether *t, int64_t now);
/* The user has paired us with this one: go there. */
void gn_tether_paired(struct gn_tether *t, struct gn_addr adapter, int64_t now);

/* The Adapter's side: who is there. */
struct gn_stations {
	uint8_t count;
	struct {
		uint8_t mac[GN_MAC_SIZE];
		int64_t heard;
	} station[GN_MAX_STATIONS];
};

/* Anything came from there. */
void gn_stations_heard(struct gn_stations *s, const uint8_t mac[GN_MAC_SIZE], int64_t now);
/* Forgets those that are silent. When the next one will be; INT64_MAX if there is none. */
int64_t gn_stations_run(struct gn_stations *s, int64_t now);

#endif
