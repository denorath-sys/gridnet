/* SPDX-License-Identifier: GPL-3.0-only */
/* The radio: ESP-NOW for the mesh, an encrypted Wi-Fi network for the link between a Terminal and
 * its Adapter: air_wifi.c, or for the emulators air_emulated.c. And the Bluetooth keyboard: keys_ble.c. */
#ifndef AIR_H
#define AIR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../../src/console/wireless.h"

/* All of GRIDNET is on this one (docs/channels.md C2). */
#define AIR_CHANNEL 6
#define AIR_FRAME_MAX 250

enum happening {
	MESH_FRAME, /* data, strength */
	MESH_SENT,
	LINK_FRAME, /* data, mac */
	NETWORK_FOUND, /* data: its name, with a 0 at the end; strength */
	SCAN_DONE,
	LINK_JOINED,
	LINK_LOST,
	KEYS_FOUND, /* data: struct gn_found id; strength */
	KEYS_CODE, /* data: uint32_t */
	KEYS_STEP, /* data: enum gn_keys_step, one byte */
	KEYS_HERE, /* data: struct gn_hid_map */
	KEYS_REPORT, /* data: its number, and what it holds */
	BYTES, /* data, from the main processor, or in an Adapter from the powerline modem */
};

struct event {
	uint8_t what;
	int8_t strength;
	uint8_t mac[6];
	uint8_t len;
	uint8_t data[AIR_FRAME_MAX];
};

/* In main.c, from any task. False if there was no room: only `wait` prevents that. */
bool post(uint8_t what, const uint8_t *mac, int8_t strength, const void *data, size_t len, bool wait);

/* See struct gn_unit_host in ../../src/unit/unit.h. */
void air_begin(bool adapter);
void air_random(void *ctx, uint8_t *out, size_t len);
void air_mesh_send(void *ctx, const uint8_t *data, size_t len);
void air_link_send(void *ctx, const uint8_t *mac, const uint8_t *data, size_t len);
void air_scan(void *ctx);
void air_join(void *ctx, const char *name, const char *passphrase);
void air_leave(void *ctx);
void air_listen(void *ctx, bool always);
void air_serve(void *ctx, const char *name, const char *passphrase);
void air_light(void *ctx, bool on);
/* What the pin says, or in the emulator the street. */
bool air_mains(bool pin);
/* The modem's pin has changed: nothing to do, but the emulator cannot see it. */
void air_pin(char which, bool low);

/* See struct gn_wireless_host in ../../src/console/wireless.h. The first, before all others. */
void keys_begin(void);
void keys_seek(void *ctx);
void keys_choose(void *ctx, const uint8_t *id);
void keys_stop(void *ctx);
void keys_forget(void *ctx);

#endif
