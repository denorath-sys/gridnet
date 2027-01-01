/* SPDX-License-Identifier: GPL-3.0-only */
#include "plc.h"

#include <string.h>

/* The characters of UM0932, 3.2 */
#define STX 0x02
#define STX_AGAIN 0x03
#define ACK 0x06
#define NAK 0x15
#define STATUS 0x3F

/* Commands, 3.3 */
#define MIB_WRITE 0x08
#define MIB_WRITTEN 0x09
#define MIB_WRITE_ERROR 0x0B
#define MIB_READ 0x0C
#define MIB_VALUE 0x0D
#define MIB_READ_ERROR 0x0F
#define SEND 0x24
#define SENT 0x25
#define HEARD 0x26
#define SEND_ERROR 0x27
#define SYNTAX_ERROR 0x36
#define HAS_RESET 0x3E

#define ERROR_BUSY 0x04
#define ERROR_HOT 0x0B

/* ms. The modem answers much faster, but we may be writing to the flash meanwhile. */
#define RESET_TIME 10
#define START_TIME 500	/* 60 by the data sheet */
#define ANSWER_TIME 500 /* for the status, ACK, and all but SENT */
#define GAP 50		/* within what it sends; it takes 10 itself */
#define TRIES 5
#define CHECK_TIME 60000
#define PATIENCE 30000 /* without the modem, until we say that there is none */
/* It takes the modem some 7 ms to notice that somebody has begun to send, and up to 45 for a packet to
 * get to it from here. Those who have waited for the same end of a packet should differ by more
 * than that. 600 was the best of 200 to 1600 for 2 to 20 that all want to send
 * (../../tests/stress_plc.c). */
#define PAUSE_MIN 20
#define PAUSE 600
#define COOLING 10000
/* After a silence, too: what makes us send may make others send at the same moment. */
#ifndef FIRST_PAUSE
#define FIRST_PAUSE 200
#endif

/* The object 01h, 4.2.2. The channel is in the band B, 95-125 kHz, with all of its 19 kHz: there
 * anybody may send whenever they like. In the band C they would have to be told by a signal at
 * 132.5 kHz, and to listen for that of others, which this modem cannot (docs/plc-coupling.md). We
 * do not use the low channel, but it had better not be where the modem has it, in the band of the
 * electricity suppliers. */
#define LOW_CHANNEL 105000
#define THREE_BYTES(v) (uint8_t)((v) >> 16), (uint8_t)((v) >> 8), (uint8_t)(v)
static const uint8_t line_settings[] = {
	0x01, THREE_BYTES(GN_PLC_FREQUENCY), THREE_BYTES(LOW_CHANNEL),
	0x0E, /* listen to the high channel; PSK; limit the current */
	GN_PLC_GAIN, 0, 0,
	0x02, /* 32 bits of preamble */
	0x35, 0x9B, 0x58, /* for FSK, as they were */
};
/* 00h, 4.2.1: give us what is heard as it is. Our packets have a CRC of their own. As this is not
 * what the modem starts with, and goes in last, it also tells us in each status that it still knows
 * its settings. */
static const uint8_t layer_settings[] = {0x00, 0x00};

static const struct {
	uint8_t command, answer;
	const uint8_t *settings;
	uint8_t len; /* of what goes out, */
	uint8_t settings_len;
} steps[] = {
	{MIB_WRITE, MIB_WRITTEN, line_settings, sizeof(line_settings), sizeof(line_settings)},
	{MIB_READ, MIB_VALUE, line_settings, 1, sizeof(line_settings)},
	{MIB_WRITE, MIB_WRITTEN, layer_settings, sizeof(layer_settings), sizeof(layer_settings)},
	{MIB_READ, MIB_VALUE, layer_settings, 1, sizeof(layer_settings)},
};
#define STEPS (sizeof(steps) / sizeof(steps[0]))
#define CHECK 1 /* the step that is repeated now and then */

/* B-PSK, coded: 4800 bit/s, with every bit sent twice in effect. The gain is in each packet, so it
 * does not depend on the settings. */
#define SEND_OPTIONS (4 << 4 | 1 << 3 | 1 << 2) /* the modulation; with a gain; the high channel */
#define SEND_HEADER 2

uint32_t gn_plc_airtime(size_t len)
{
	/* 4 bytes of preamble, 4 of the unique word and the mode at 9600 bit/s; the length. */
	return 7500 + ((uint32_t)len + 1) * 5000 / 3;
}

static void idle(struct gn_plc *p)
{
	if (p->transfer == GN_PLC_ASKED) {
		p->host.request(p->host.ctx, false);
	}
	p->transfer = GN_PLC_IDLE;
	if (p->sending) {
		p->sending = false;
		p->host.done(p->host.ctx, false);
	}
}

static void hold_off(struct gn_plc *p, uint32_t least, uint32_t most_more, int64_t now)
{
	const int64_t at = now + least + p->host.random(p->host.ctx, most_more);

	p->not_before = at > p->not_before ? at : p->not_before;
}

/* There is a new modem behind the pins, as far as we know. */
static void configure(struct gn_plc *p, int64_t now)
{
	idle(p);
	p->state = GN_PLC_CONFIGURING;
	p->step = 0;
	p->tries = 0;
	p->not_before = now;
}

static void reset(struct gn_plc *p, int64_t now)
{
	idle(p);
	p->state = GN_PLC_RESET;
	p->resets++;
	p->until = now + (p->failures ? 1000ll << (p->failures < 6 ? p->failures : 6) : RESET_TIME);
	p->failures = (uint8_t)(p->failures < 6 ? p->failures + 1 : 6);
	p->host.reset(p->host.ctx, true);
}

/* It did not work. */
static void again(struct gn_plc *p, int64_t now)
{
	idle(p);
	if (++p->tries >= TRIES) {
		reset(p, now);
	} else {
		p->not_before = now + 20;
	}
}

static void give(struct gn_plc *p, uint8_t command, uint8_t *frame, size_t len, int64_t now)
{
	uint16_t sum = (uint16_t)(command + len);

	for (size_t i = 0; i < len; i++) {
		sum = (uint16_t)(sum + frame[3 + i]);
	}
	frame[0] = STX;
	frame[1] = (uint8_t)len;
	frame[2] = command;
	frame[3 + len] = (uint8_t)sum;
	frame[4 + len] = (uint8_t)(sum >> 8);
	p->transfer = GN_PLC_GIVEN;
	p->until = now + ANSWER_TIME;
	p->last_command = 0; /* what comes now may well be the same as before */
	p->host.write(p->host.ctx, frame, 5 + len, true);
}

/* The modem listens to us now, and says how it is. */
static void on_status(struct gn_plc *p, uint8_t status, int64_t now)
{
	uint8_t frame[5 + SEND_HEADER + GN_PLC_MAX];

	if (p->transfer != GN_PLC_ASKED) {
		return; /* too late */
	}
	if (p->state == GN_PLC_CONFIGURING || now >= p->check_at) {
		const uint8_t step = p->state == GN_PLC_CONFIGURING ? p->step : CHECK;

		memcpy(frame + 3, steps[step].settings, steps[step].len);
		give(p, steps[step].command, frame, steps[step].len, now);
		return;
	}
	p->temperature = status >> 6;
	if (status >> 3 & 3) { /* no longer what we have set */
		configure(p, now);
	} else if (p->temperature == 3) {
		idle(p);
		hold_off(p, COOLING, PAUSE, now);
	} else if (status & 6) { /* it is receiving, or sending */
		p->busy++;
		idle(p);
		hold_off(p, PAUSE_MIN, PAUSE, now);
	} else {
		const size_t len = p->host.take(p->host.ctx, frame + 3 + SEND_HEADER);

		if (!len || len > GN_PLC_MAX) {
			idle(p);
			return;
		}
		p->sending = true;
		frame[3] = SEND_OPTIONS;
		frame[4] = GN_PLC_GAIN;
		give(p, SEND, frame, SEND_HEADER + len, now);
	}
}

/* The transfer is over, and was good. */
static void over(struct gn_plc *p, bool finished)
{
	p->transfer = GN_PLC_IDLE;
	p->tries = 0;
	if (p->sending) {
		p->sending = false;
		p->host.done(p->host.ctx, finished);
	}
}

static void on_configured(struct gn_plc *p, uint8_t command, const uint8_t *data, size_t len, int64_t now)
{
	const uint8_t step = p->state == GN_PLC_CONFIGURING ? p->step : CHECK;

	if (p->sending || command != steps[step].answer) {
		return;
	}
	if (command == MIB_VALUE && (len != steps[step].settings_len - 1u || memcmp(data, steps[step].settings + 1, len) != 0)) {
		/* It has not done what we said, or has forgotten it. */
		if (p->state == GN_PLC_CONFIGURING) {
			reset(p, now);
		} else {
			configure(p, now);
		}
		return;
	}
	over(p, true);
	if (p->state == GN_PLC_CONFIGURING && ++p->step == STEPS) {
		p->state = GN_PLC_READY;
		p->failures = 0;
	}
	if (p->state == GN_PLC_READY) {
		p->check_at = now + CHECK_TIME;
	}
}

static void on_sent(struct gn_plc *p, const uint8_t *data, size_t len, int64_t now)
{
	if (!p->sending || len < 3) {
		return;
	}
	p->sent++;
	p->temperature = data[0] & 3;
	p->overcurrents += data[2] >> 7;
	over(p, true);
	hold_off(p, p->temperature == 3 ? COOLING : p->temperature == 2 ? 2000 : PAUSE_MIN, PAUSE, now);
	if ((data[0] >> 2 & 31) > GN_PLC_GAIN) {
		reset(p, now); /* louder than we may be */
	}
}

static void on_send_error(struct gn_plc *p, uint8_t error, int64_t now)
{
	if (!p->sending) {
		return;
	}
	if (error == ERROR_BUSY || error == ERROR_HOT) {
		p->busy += error == ERROR_BUSY;
		over(p, false);
		hold_off(p, error == ERROR_HOT ? COOLING : PAUSE_MIN, PAUSE, now);
	} else {
		p->refused++;
		over(p, true); /* it will not like it better the next time */
		p->check_at = now;
	}
}

static void on_frame(struct gn_plc *p, const uint8_t *frame, uint16_t sum, int64_t now)
{
	const uint8_t len = frame[1], command = frame[2], ack = ACK;
	const uint8_t *data = frame + 3;

	p->host.write(p->host.ctx, &ack, 1, false);
	if (frame[0] == STX_AGAIN && command == p->last_command && len == p->last_len && sum == p->last_sum) {
		return; /* our ACK came too late */
	}
	p->last_command = command;
	p->last_len = len;
	p->last_sum = sum;
	if (command == HAS_RESET) {
		configure(p, now); /* we have done that, or it has by itself */
		return;
	}
	if (command == HEARD) {
		if (len > 4) {
			p->received++;
			p->snr = (int8_t)data[1];
			hold_off(p, PAUSE_MIN, PAUSE, now);
			p->host.heard(p->host.ctx, data + 4, len - 4u);
		}
		return;
	}
	if (p->transfer != GN_PLC_GIVEN && p->transfer != GN_PLC_AWAITING) {
		return; /* nobody has asked */
	}
	switch (command) {
	case MIB_WRITTEN:
	case MIB_VALUE:
		on_configured(p, command, data, len, now);
		break;
	case SENT:
		on_sent(p, data, len, now);
		break;
	case SEND_ERROR:
		on_send_error(p, len ? data[0] : 0, now);
		break;
	case MIB_WRITE_ERROR:
	case MIB_READ_ERROR:
	case SYNTAX_ERROR:
		again(p, now);
		break;
	default:
		break;
	}
}

static void drop(struct gn_plc *p, size_t n)
{
	p->len -= n;
	memmove(p->rx, p->rx + n, p->len);
}

/* What does not begin or end like something it says is skipped byte by byte. It repeats a frame that
 * we do not acknowledge, so there is no need to complain. */
static void parse(struct gn_plc *p, int64_t now)
{
	while (p->len && p->state != GN_PLC_RESET) {
		const uint8_t first = p->rx[0];

		if (first == STX || first == STX_AGAIN) {
			const size_t whole = p->len < 2 ? sizeof(p->rx) : 5u + p->rx[1];
			uint16_t sum = 0;

			if (p->len < whole) {
				return;
			}
			for (size_t i = 1; i < whole - 2; i++) {
				sum = (uint16_t)(sum + p->rx[i]);
			}
			if (p->rx[whole - 2] == (uint8_t)sum && p->rx[whole - 1] == sum >> 8) {
				on_frame(p, p->rx, sum, now);
				drop(p, whole);
			} else {
				drop(p, 1);
			}
		} else if (first == STATUS) {
			if (p->len < 2) {
				return;
			}
			on_status(p, p->rx[1], now);
			drop(p, 2);
		} else {
			if (first == ACK && p->transfer == GN_PLC_GIVEN) {
				p->transfer = GN_PLC_AWAITING;
				p->until = now + ANSWER_TIME + (p->sending ? gn_plc_airtime(GN_PLC_MAX) / 1000 : 0);
			} else if (first == NAK && p->transfer == GN_PLC_GIVEN) {
				again(p, now);
			}
			drop(p, 1);
		}
	}
}

void gn_plc_bytes(struct gn_plc *p, const uint8_t *data, size_t len, int64_t now)
{
	if (p->state == GN_PLC_RESET) {
		return;
	}
	p->byte_at = now;
	while (len-- && p->state != GN_PLC_RESET) { /* what it says may have been a reason to begin again */
		p->rx[p->len++] = *data++; /* a whole frame just fits, and does not stay */
		parse(p, now);
	}
}

void gn_plc_init(struct gn_plc *p, const struct gn_plc_host *host, int64_t now)
{
	memset(p, 0, sizeof(*p));
	p->host = *host;
	p->host.request(p->host.ctx, false);
	reset(p, now);
	p->resets = 0;
}

static bool due(const struct gn_plc *p, bool waiting, int64_t now)
{
	return now >= p->not_before && (p->state == GN_PLC_CONFIGURING || waiting || now >= p->check_at);
}

void gn_plc_run(struct gn_plc *p, bool waiting, int64_t now)
{
	while (p->len && now - p->byte_at > GAP) {
		drop(p, 1); /* the rest of this one will not come any more */
		parse(p, now);
	}
	if (p->state == GN_PLC_RESET && now >= p->until) {
		p->host.reset(p->host.ctx, false);
		p->state = GN_PLC_STARTING;
		p->until = now + START_TIME;
		p->len = 0;
		p->last_command = 0;
	} else if (p->state == GN_PLC_STARTING && now >= p->until) {
		configure(p, now); /* perhaps we have only missed that it is there */
	} else if (p->state >= GN_PLC_CONFIGURING && p->transfer != GN_PLC_IDLE && now >= p->until) {
		again(p, now);
	}
	if (waiting && !p->waiting) {
		hold_off(p, 0, FIRST_PAUSE, now);
	}
	p->waiting = waiting;
	if (p->state >= GN_PLC_CONFIGURING && p->transfer == GN_PLC_IDLE && due(p, waiting, now)) {
		p->transfer = GN_PLC_ASKED;
		p->until = now + ANSWER_TIME;
		p->host.request(p->host.ctx, true);
	}
	if (p->state == GN_PLC_READY) {
		p->ready_at = now;
		p->was_ready = true;
	} else if (p->was_ready && now - p->ready_at >= PATIENCE) {
		p->was_ready = false;
	}
}

int64_t gn_plc_next(const struct gn_plc *p, bool waiting)
{
	int64_t at;

	if (p->state < GN_PLC_CONFIGURING || p->transfer != GN_PLC_IDLE) {
		at = p->until;
	} else if (p->state == GN_PLC_CONFIGURING || waiting) {
		at = p->not_before;
	} else {
		at = p->check_at > p->not_before ? p->check_at : p->not_before;
	}
	if (p->state != GN_PLC_READY && p->was_ready && p->ready_at + PATIENCE < at) {
		at = p->ready_at + PATIENCE;
	}
	if (p->len && p->byte_at + GAP + 1 < at) {
		at = p->byte_at + GAP + 1;
	}
	return at;
}

bool gn_plc_up(const struct gn_plc *p, int64_t now)
{
	return p->state == GN_PLC_READY || (p->was_ready && now - p->ready_at < PATIENCE);
}
