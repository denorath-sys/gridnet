/* SPDX-License-Identifier: GPL-3.0-only */
/* An ST7580 as its manual describes it (UM0932 rev. 3 and the data sheet), as far as our driver uses
 * it, and with the faults that a real one may have. It checks what must never happen: something
 * on the powerline that is not in our band, or louder than it may be. Times in ms. */
#ifndef MODEM_H
#define MODEM_H

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Not taken from plc.h: who changes them there shall have to think again. docs/plc-coupling.md */
#ifndef MODEM_TIC
#define MODEM_TIC 10 /* ms between two characters */
#endif
#define MODEM_LOUDEST 18
#define MODEM_LOWEST (95000 + 9600)   /* the main lobe of 9600 symbols a second */
#define MODEM_HIGHEST (125000 - 9600)

struct modem {
	void *ctx;
	void (*to_host)(void *ctx, const uint8_t *data, size_t len);
	/* Begins to send, for so long. It wants modem_run() in time to know that it has ended. */
	void (*on_line)(void *ctx, const uint8_t *data, size_t len, int64_t duration);
	uint32_t (*random)(void *ctx, uint32_t below);

	/* Faults, one in so many; 0 for never. */
	uint32_t garbles, forgets, hangs;
	bool dead;	 /* or not there at all */
	uint8_t warmth; /* the zone, 0-3 */
	bool refuses_settings, louder;

	bool held, asked, hung;
	int64_t boot_at; /* 0: it runs */
	uint8_t cause;
	uint8_t layer, line[14];
	bool written[2]; /* since it got power */
	/* to the host, one after the other; each until it is acknowledged */
	struct {
		uint8_t frame[260];
		size_t len;
	} out[8];
	unsigned outs;
	int64_t out_at; /* it has gone out, and been sent so many times */
	unsigned out_tries;
	/* from the host */
	bool allowed;
	int64_t allowed_at, byte_at;
	uint8_t in[260];
	size_t in_len;
	/* the line */
	int64_t sending_until, hearing_until;
	uint8_t confirm[3];

	unsigned sent, violations, resets, unasked, too_long, given_up;
};

static inline uint32_t modem_random(struct modem *m, uint32_t below) { return m->random(m->ctx, below); }
static inline bool modem_faulty(struct modem *m, uint32_t one_in) { return one_in && modem_random(m, one_in) == 0; }

static inline void modem_say(struct modem *m, const uint8_t *data, size_t len)
{
	uint8_t copy[260];

	memcpy(copy, data, len);
	if (modem_faulty(m, m->garbles)) {
		copy[modem_random(m, (uint32_t)len)] = (uint8_t)modem_random(m, 256);
	} else if (modem_faulty(m, m->garbles)) {
		len = modem_random(m, (uint32_t)len); /* the rest is lost */
	}
	if (len) {
		m->to_host(m->ctx, copy, len);
	}
}

static inline void modem_frame(struct modem *m, uint8_t command, const uint8_t *data, size_t len)
{
	uint8_t *f;
	uint16_t sum = (uint16_t)(command + len);

	if (m->outs == 8) {
		return;
	}
	f = m->out[m->outs].frame;
	f[0] = 2;
	f[1] = (uint8_t)len;
	f[2] = command;
	for (size_t i = 0; i < len; i++) {
		f[3 + i] = data[i];
		sum = (uint16_t)(sum + data[i]);
	}
	f[3 + len] = (uint8_t)sum;
	f[4 + len] = (uint8_t)(sum >> 8);
	m->out[m->outs++].len = len + 5;
}

static inline void modem_defaults(struct modem *m)
{
	static const uint8_t line[14] = {0x01, 0x4F, 0xF0, 0x01, 0x19, 0x40, 0x0E, 0x15, 0, 0, 0x02, 0x35, 0x9B, 0x58};

	m->layer = 0x11;
	memcpy(m->line, line, sizeof(line));
	m->written[0] = m->written[1] = false;
}

static inline void modem_boot(struct modem *m, uint8_t cause, int64_t now)
{
	m->cause = cause;
	m->boot_at = now + 60;
	m->outs = m->out_tries = 0;
	m->in_len = 0;
	m->allowed = false;
	m->hung = false;
	m->sending_until = 0;
	m->resets++;
}

static inline void modem_power(struct modem *m, int64_t now)
{
	modem_defaults(m);
	m->asked = m->held = false;
	m->hearing_until = 0;
	modem_boot(m, 0, now);
}

/* The pins: `low` is what makes them do something. */
static inline void modem_reset(struct modem *m, bool low, int64_t now)
{
	if (m->held && !low) {
		modem_boot(m, 0, now);
	}
	m->held = low;
}

static inline bool modem_deaf(const struct modem *m) { return m->dead || m->held || m->hung || m->boot_at; }

static inline void modem_status(struct modem *m, int64_t now)
{
	const uint8_t s[2] = {0x3F, (uint8_t)((m->written[0] && m->written[1] ? 0 : 1) | (now < m->sending_until ? 2 : 0) |
					      (now < m->hearing_until ? 4 : 0) | (m->layer & 3) << 3 | m->warmth << 6)};

	m->allowed = true;
	m->allowed_at = now;
	m->in_len = 0;
	modem_say(m, s, 2);
}

static inline void modem_request(struct modem *m, bool low, int64_t now)
{
	const bool falls = low && !m->asked;

	m->asked = low;
	if (falls && !modem_deaf(m) && !m->outs) {
		modem_status(m, now);
	} else if (!low && m->in_len == 0) {
		m->allowed = false; /* it has thought better of it */
	}
}

static inline void modem_execute(struct modem *m, uint8_t command, const uint8_t *d, size_t len, int64_t now)
{
	const uint32_t frequency = (uint32_t)m->line[0] << 16 | (uint32_t)m->line[1] << 8 | m->line[2];
	uint8_t error = 0;

	switch (command) {
	case 0x08:
		error = !(len == 2 && d[0] == 0) && !(len == 15 && d[0] == 1) ? 2 : 0;
		if (error || m->refuses_settings) {
			error = error ? error : 3;
			modem_frame(m, 0x0B, &error, 1);
		} else {
			memcpy(d[0] ? m->line : &m->layer, d + 1, len - 1);
			m->written[d[0]] = true;
			modem_frame(m, 0x09, NULL, 0);
		}
		break;
	case 0x0C:
		if (len != 1 || d[0] > 1) {
			error = 2;
			modem_frame(m, 0x0F, &error, 1);
		} else {
			modem_frame(m, 0x0D, d[0] ? m->line : &m->layer, d[0] ? 14 : 1);
		}
		break;
	case 0x24:
		error = len < 3 || len > 255 ? 2 : m->warmth == 3 ? 0x0B : now < m->hearing_until || now < m->sending_until ? 4 : 0;
		if (error) {
			modem_frame(m, 0x27, &error, 1);
			break;
		}
		assert(d[0] == 0x4C); /* B-PSK coded, at any time; its own gain; the high channel of the settings */
		assert(d[1] <= MODEM_LOUDEST && frequency >= MODEM_LOWEST && frequency <= MODEM_HIGHEST);
		m->confirm[0] = (uint8_t)(m->warmth | (d[1] + m->louder) << 2);
		m->confirm[1] = (uint8_t)(d[1] << 2);
		m->confirm[2] = 0;
		/* 9 bytes at 9600 bit/s; the length and what it is of at 4800 */
		m->sending_until = now + 8 + ((int64_t)len - 1) * 10 / 6;
		assert(m->sending_until - now < 1000);
		m->sent++;
		m->on_line(m->ctx, d + 2, len - 2, m->sending_until - now);
		break;
	default:
		error = command;
		modem_frame(m, 0x36, &error, 1);
		break;
	}
}

/* From the host. A command comes in two parts: `more` follows. */
static inline void modem_bytes(struct modem *m, const uint8_t *data, size_t len, int64_t now)
{
	if (modem_deaf(m)) {
		return;
	}
	if (m->in_len && now - m->byte_at > MODEM_TIC) {
		m->in_len = 0;
	}
	m->byte_at = now;
	while (len--) {
		const uint8_t c = *data++;

		if (m->in_len == 0) {
			if ((c == 6 || c == 0x15) && m->outs && m->out_tries) {
				if (c == 6) {
					memmove(&m->out[0], &m->out[1], --m->outs * sizeof(m->out[0]));
					m->out_tries = 0;
				}
				continue;
			}
			if (c != 2) {
				continue;
			}
			if (!m->allowed || now - m->allowed_at > 200) {
				m->unasked++;
				return; /* it ignores it */
			}
		}
		if (m->in_len < sizeof(m->in)) {
			m->in[m->in_len++] = c;
		}
		if (m->in_len >= 5 && m->in_len == 5u + m->in[1]) {
			const uint8_t answer = 6, no = 0x15;
			const size_t size = m->in_len;
			uint16_t sum = 0;

			for (size_t i = 1; i < size - 2; i++) {
				sum = (uint16_t)(sum + m->in[i]);
			}
			m->in_len = 0;
			m->allowed = false;
			if (modem_faulty(m, m->hangs)) {
				m->hung = true;
				return;
			}
			if (modem_faulty(m, m->garbles) || (uint8_t)sum != m->in[size - 2] || sum >> 8 != c) {
				modem_say(m, &no, 1);
				return;
			}
			assert(!m->asked);
			modem_say(m, &answer, 1);
			modem_execute(m, m->in[2], m->in + 3, m->in[1], now);
			return;
		}
	}
}

/* Something is on the line, or was: `len` 0 if it could not be made out. */
static inline void modem_hears(struct modem *m, int64_t until)
{
	if (!modem_deaf(m)) {
		m->hearing_until = until > m->hearing_until ? until : m->hearing_until;
	}
}

static inline void modem_heard(struct modem *m, const uint8_t *data, size_t len)
{
	uint8_t d[255] = {0x8C, 20, 0, 0};

	if (!modem_deaf(m) && (m->layer & 3) == 0 && len) {
		assert(len <= 251);
		memcpy(d + 4, data, len);
		modem_frame(m, 0x26, d, len + 4);
	}
}

static inline void modem_run(struct modem *m, int64_t now)
{
	if (m->dead || m->held) {
		return;
	}
	if (m->boot_at && now >= m->boot_at) {
		uint8_t why = m->cause;

		m->boot_at = 0;
		if (modem_faulty(m, m->forgets)) {
			modem_defaults(m);
		}
		why = (uint8_t)(why | (m->written[0] ? 0 : 8) | (m->written[1] ? 0 : 16) | 32 | 4);
		modem_frame(m, 0x3E, &why, 1);
	}
	if (m->boot_at || m->hung) {
		return;
	}
	if (m->sending_until && now >= m->sending_until) {
		const uint8_t d[5] = {m->confirm[0], m->confirm[1], m->confirm[2], 0, 0};

		m->sending_until = 0;
		modem_frame(m, 0x25, d, 5);
	}
	if (m->in_len && now - m->byte_at > MODEM_TIC) {
		m->in_len = 0;
	}
	if (m->outs && m->in_len == 0) {
		if (m->out_tries && now - m->out_at >= 40 && m->out_tries == 2) {
			memmove(&m->out[0], &m->out[1], --m->outs * sizeof(m->out[0]));
			m->out_tries = 0;
			m->given_up++;
		}
		if (m->outs && (!m->out_tries || now - m->out_at >= 40)) {
			m->out[0].frame[0] = m->out_tries ? 3 : 2;
			m->out_tries++;
			m->out_at = now + (int64_t)m->out[0].len / 6; /* until it is through */
			modem_say(m, m->out[0].frame, m->out[0].len);
			return;
		}
	}
	if (!m->outs && m->asked && !m->allowed) {
		modem_status(m, now);
	}
}

static inline int64_t modem_next(const struct modem *m)
{
	int64_t at = INT64_MAX;

	if (m->dead || m->held) {
		return at;
	}
	if (m->boot_at) {
		return m->boot_at;
	}
	if (m->hung) {
		return at;
	}
	if (m->sending_until) {
		at = m->sending_until;
	}
	if (m->outs) {
		const int64_t out = m->in_len ? m->byte_at + MODEM_TIC + 1 : !m->out_tries ? 0 : m->out_at + 40;

		at = out < at ? out : at;
	}
	return at;
}

#endif
