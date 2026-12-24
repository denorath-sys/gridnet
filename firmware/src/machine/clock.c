/* SPDX-License-Identifier: GPL-3.0-only */
/* Registers and bits are from the DS3231M's data sheet, Rev 7. */
#include "clock.h"

#include "../ui/text.h"

#define ADDRESS 0xD0
#define STATUS 0x0F
#define STOPPED 0x80 /* it was without power, or has not been set */

static void start(const struct gn_clock_host *h)
{
	h->wires(h->ctx, true, true);
	h->wires(h->ctx, true, false);
	h->wires(h->ctx, false, false);
}

static void stop(const struct gn_clock_host *h)
{
	h->wires(h->ctx, false, false);
	h->wires(h->ctx, true, false);
	h->wires(h->ctx, true, true);
}

/* One bit out and in. */
static bool bit(const struct gn_clock_host *h, bool out)
{
	bool in;

	h->wires(h->ctx, false, out);
	h->wires(h->ctx, true, out);
	in = h->sda(h->ctx);
	h->wires(h->ctx, false, out);
	return in;
}

/* True if it was acknowledged. */
static bool send(const struct gn_clock_host *h, uint8_t byte)
{
	for (int i = 7; i >= 0; i--) {
		bit(h, byte >> i & 1);
	}
	return !bit(h, true);
}

static uint8_t receive(const struct gn_clock_host *h, bool more)
{
	uint8_t byte = 0;

	for (int i = 0; i < 8; i++) {
		byte = (uint8_t)(byte << 1 | bit(h, true));
	}
	bit(h, !more);
	return byte;
}

static bool begin(const struct gn_clock_host *h, uint8_t reg)
{
	/* If it still sends a byte, it lets go after at most nine clocks. */
	h->wires(h->ctx, true, true);
	for (int i = 0; i < 9 && !h->sda(h->ctx); i++) {
		h->wires(h->ctx, false, true);
		h->wires(h->ctx, true, true);
	}
	start(h);
	return send(h, ADDRESS) && send(h, reg);
}

static bool read(const struct gn_clock_host *h, uint8_t reg, uint8_t *to, unsigned len)
{
	bool ok = begin(h, reg);

	if (ok) {
		start(h);
		ok = send(h, ADDRESS | 1);
	}
	for (unsigned i = 0; ok && i < len; i++) {
		to[i] = receive(h, i + 1 < len);
	}
	stop(h);
	return ok;
}

static bool write(const struct gn_clock_host *h, uint8_t reg, const uint8_t *from, unsigned len)
{
	bool ok = begin(h, reg);

	for (unsigned i = 0; ok && i < len; i++) {
		ok = send(h, from[i]);
	}
	stop(h);
	return ok;
}

static uint8_t bcd(unsigned n)
{
	return (uint8_t)(n / 10 << 4 | n % 10);
}

bool gn_clock_get(const struct gn_clock_host *host, uint32_t *time)
{
	uint8_t status, r[7];
	uint8_t text[16] = "20..-..-.. ..:..";
	static const uint8_t from[5] = {6, 5, 4, 2, 1};

	if (!read(host, STATUS, &status, 1) || !read(host, 0, r, sizeof(r))) {
		return false;
	}
	r[5] &= 0x7F; /* the century */
	for (unsigned i = 0; i < 5; i++) {
		text[2 + 3 * i] = (uint8_t)('0' + (r[from[i]] >> 4));
		text[3 + 3 * i] = (uint8_t)('0' + (r[from[i]] & 15));
	}
	*time = status & STOPPED ? 0 : gn_text_to_time(text, sizeof(text));
	if (*time) {
		*time += (r[0] >> 4 & 7) * 10u + (r[0] & 15);
	}
	return true;
}

bool gn_clock_set(const struct gn_clock_host *host, uint32_t time)
{
	const struct gn_date d = gn_text_date(time);
	const uint8_t r[7] = {bcd(time % 60), bcd(d.minute), bcd(d.hour), (uint8_t)(d.weekday + 1), bcd(d.day), bcd(d.month),
			      bcd(d.year % 100u)};
	const uint8_t running = 0;

	/* Until the second it counts as not set. */
	return write(host, 0, r, sizeof(r)) && write(host, STATUS, &running, 1);
}
