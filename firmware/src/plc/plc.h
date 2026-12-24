/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The driver of the powerline modem, an ST7580: it resets and configures it, listens before it
 * sends, and starts over when it does not answer. After ST's user manual UM0932. Plain C99, no
 * RTOS, no allocation; ../../radio has what touches the pins.
 *
 * The level and the frequency are not for others to choose, because they decide whether this may
 * be connected to the mains at all (docs/electrical-safety.md): no function takes them.
 *
 * One task owns a struct gn_plc. No function may be called from inside a callback.
 */
#ifndef GRIDNET_PLC_H
#define GRIDNET_PLC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GN_PLC_MAX 251 /* what the modem can receive at once: just a whole packet */
#define GN_PLC_FREQUENCY 110000 /* Hz */
#define GN_PLC_GAIN 18 /* of 31, in steps of 1 dB */

struct gn_plc_host {
	void *ctx;
	/* The pin RESETN: low while `on`. */
	void (*reset)(void *ctx, bool on);
	/* The pin T_REQ: low while `on`. */
	void (*request)(void *ctx, bool on);
	/* To the modem. With `command`, T_REQ must go high after the first byte. */
	void (*write)(void *ctx, const uint8_t *data, size_t len, bool command);
	/* The powerline is free: the packet to be sent, whole. Returns its size, 0 if there is none after
	 * all. It is ours until done() says whether it is `finished`, or to be offered again. */
	size_t (*take)(void *ctx, uint8_t out[GN_PLC_MAX]);
	void (*done)(void *ctx, bool finished);
	/* From the powerline, broken or not. */
	void (*heard)(void *ctx, const uint8_t *data, size_t len);
	uint32_t (*random)(void *ctx, uint32_t max);
};

enum gn_plc_state { GN_PLC_RESET, GN_PLC_STARTING, GN_PLC_CONFIGURING, GN_PLC_READY };

struct gn_plc {
	struct gn_plc_host host;
	enum gn_plc_state state;
	uint8_t step; /* of configuring */
	enum { GN_PLC_IDLE, GN_PLC_ASKED, GN_PLC_GIVEN, GN_PLC_AWAITING } transfer;
	bool sending;	  /* the transfer is a packet */
	uint8_t tries;	  /* in vain */
	uint8_t failures; /* resets in vain */
	int64_t until;	  /* the state, or the transfer, may take */
	int64_t not_before, check_at;
	bool waiting;	  /* there was something to be sent the last time we looked */
	int64_t ready_at; /* it was ready the last time */
	bool was_ready;
	/* From the modem */
	uint8_t rx[260];
	size_t len;
	int64_t byte_at;
	uint8_t last_command, last_len;
	uint16_t last_sum;
	/* For people. */
	uint32_t sent, received, refused, busy, resets, overcurrents;
	uint8_t temperature; /* 0-3: below 70, 100 and 125 degrees, and above */
	int8_t snr;	     /* dB, of what was heard last */
};

void gn_plc_init(struct gn_plc *p, const struct gn_plc_host *host, int64_t now);
/* `waiting`: there is something to be sent. */
void gn_plc_run(struct gn_plc *p, bool waiting, int64_t now);
int64_t gn_plc_next(const struct gn_plc *p, bool waiting);
void gn_plc_bytes(struct gn_plc *p, const uint8_t *data, size_t len, int64_t now);

/* Does the modem work? A short interruption does not count. */
bool gn_plc_up(const struct gn_plc *p, int64_t now);

/* us on the powerline for a packet of `len` bytes. */
uint32_t gn_plc_airtime(size_t len);

#endif
