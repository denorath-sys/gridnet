/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The whole program of an ESP32-C3, as far as it knows nothing about its chip: it joins the
 * node, the keys, the storage, pairing and the link between a Terminal and its Adapter
 * (docs/channels.md C5), and in an Adapter the powerline. The one in a Terminal also talks to the main processor
 * (docs/console.md); the one in an Adapter shows the code for pairing with its light. Plain
 * C99, no RTOS, no allocation. ../../radio has the rest.
 *
 * One task owns a struct gn_unit. No function may be called from inside a callback.
 *
 *     gn_unit_init(&u, role, powered, &host, now);
 *     for (;;) {
 *             wait until something happens, at most until gn_unit_next(&u);
 *             tell it with one of the functions below;
 *             gn_unit_run(&u, now);
 *     }
 */
#ifndef GRIDNET_UNIT_H
#define GRIDNET_UNIT_H

#include "../console/console.h"
#include "../plc/plc.h"
#include "air.h"
#include "link.h"
#include "rhythm.h"

enum gn_role { GN_TERMINAL, GN_ADAPTER };

struct gn_unit_host {
	void *ctx;
	struct gn_flash flash;
	/* From the hardware generator, with the radio on. */
	void (*random)(void *ctx, uint8_t *out, size_t len);
	/* An ESP-NOW frame to everybody. Calls for gn_unit_sent(). */
	void (*mesh_send)(void *ctx, const uint8_t *data, size_t len);
	/* Over the encrypted link: to this Terminal, or if `mac` is NULL, to our Adapter. */
	void (*link_send)(void *ctx, const uint8_t *mac, const uint8_t *data, size_t len);

	/* --- Only in a Terminal --- */
	/* To the main processor. */
	void (*write)(void *ctx, const uint8_t *data, size_t len);
	/* See struct gn_link_host. */
	void (*scan)(void *ctx);
	void (*join)(void *ctx, const char *name, const char *passphrase);
	void (*leave)(void *ctx);
	/* Must the radio hear everything? Otherwise it may sleep, and wake up only for the beacons of
	 * the network it has joined, if any. */
	void (*listen)(void *ctx, bool always);
	/* See struct gn_wireless_host. */
	void (*keys_seek)(void *ctx);
	void (*keys_choose)(void *ctx, const uint8_t id[GN_FOUND_ID]);
	void (*keys_stop)(void *ctx);
	void (*keys_forget)(void *ctx);
	/* Reboot, once what was given to write() has gone out. */
	void (*restart)(void *ctx);

	/* --- Only in an Adapter --- */
	/* Our own network, from now on. */
	void (*serve)(void *ctx, const char *name, const char *passphrase);
	void (*light)(void *ctx, bool on);
	/* Does the mains supply work? If it fails, the capacitor on the board is good for some seconds. */
	bool (*mains)(void *ctx);
	/* The powerline modem: see struct gn_plc_host. */
	void (*modem_reset)(void *ctx, bool on);
	void (*modem_request)(void *ctx, bool on);
	void (*modem_write)(void *ctx, const uint8_t *data, size_t len, bool command);
};

struct gn_unit {
	struct gn_unit_host host;
	enum gn_role role;
	int64_t now;
	bool running; /* the node: it has an address */
	bool linked;
	bool must_renew; /* the Adapter has got another address or network */
	int64_t hour_at;
	int64_t show_at; /* when to tell everybody again that we are here */
	uint32_t shows;
	struct gn_storage storage;
	struct gn_auth auth;
	struct gn_node node;
	struct gn_air mesh;
	struct gn_rhythm rhythm; /* when the mesh listens */
	uint32_t received, refused; /* frames from the mesh, and those that are nothing of ours */
	uint8_t packet[GN_PACKET_MAX];
	union {
		struct {
			struct gn_inbox inbox;
			struct gn_console console;
			struct gn_tether tether;
			struct gn_wireless wireless;
			int64_t listen_until; /* somebody is pairing */
			bool listening;
		} terminal;
		struct {
			struct gn_adapter pairing;
			struct gn_stations stations;
			bool open; /* can be paired with, until gn_adapter says otherwise */
			bool lit;
			/* GN_ON_BENCH: it has never had mains, so there is nothing to lose. */
			enum { GN_ON_BENCH, GN_ON_MAINS, GN_ON_CAPACITOR } supply;
			int64_t supply_at; /* since when the board says otherwise */
			int64_t farewell_at;
			uint8_t farewells;
			int64_t light_at, silent_at;
			struct gn_plc plc;
			struct gn_air waiting; /* for the powerline */
			bool offered; /* the first of them: the modem has it */
			bool on_line;
		} adapter;
	} is;
};

/* `powered`: it has just got power, and not only restarted. Only then can an Adapter that belongs
 * to somebody be paired with. False if the flash cannot be used. */
bool gn_unit_init(struct gn_unit *u, enum gn_role role, bool powered, const struct gn_unit_host *host, int64_t now);
void gn_unit_run(struct gn_unit *u, int64_t now);
int64_t gn_unit_next(const struct gn_unit *u);

/* From the mesh radio, and how strong it was in dBm. */
void gn_unit_mesh(struct gn_unit *u, const uint8_t *data, size_t len, int8_t strength, int64_t now);
/* What mesh_send() got is out, or has failed. */
void gn_unit_sent(struct gn_unit *u, int64_t now);
/* From the link. `mac`: from which Terminal; not used in a Terminal. */
void gn_unit_link(struct gn_unit *u, const uint8_t mac[GN_MAC_SIZE], const uint8_t *data, size_t len, int64_t now);

/* Only in an Adapter: bytes from the powerline modem. */
void gn_unit_modem(struct gn_unit *u, const uint8_t *data, size_t len, int64_t now);

/* Only in a Terminal: bytes from the main processor, and see link.h. */
void gn_unit_bytes(struct gn_unit *u, const uint8_t *data, size_t len, int64_t now);
void gn_unit_found(struct gn_unit *u, const char *name, int8_t strength);
void gn_unit_scanned(struct gn_unit *u, int64_t now);
void gn_unit_joined(struct gn_unit *u, int64_t now);
void gn_unit_lost(struct gn_unit *u, int64_t now);
/* From Bluetooth: see wireless.h. */
void gn_unit_keys_found(struct gn_unit *u, const uint8_t id[GN_FOUND_ID], int8_t strength);
void gn_unit_keys_code(struct gn_unit *u, uint32_t code);
void gn_unit_keys_step(struct gn_unit *u, enum gn_keys_step step);
void gn_unit_keys_here(struct gn_unit *u, const struct gn_hid_map *map);
void gn_unit_keys_report(struct gn_unit *u, uint8_t report, const uint8_t *data, size_t len, int64_t now);

#endif
