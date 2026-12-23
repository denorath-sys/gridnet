/* SPDX-License-Identifier: GPL-3.0-only */
#include "stream.h"

#include <string.h>

const uint8_t gn_prefix[GN_PREFIX_SIZE] = {0xAA, 0xAA, 0xAA, 0x55};

static void drop(struct gn_stream *s, size_t n)
{
	s->len = (uint16_t)(s->len - n);
	memmove(s->buf, s->buf + n, s->len);
}

static size_t min(size_t a, size_t b)
{
	return a < b ? a : b;
}

/* Drop everything before the first prefix, or the first beginning of one that
 * is cut off by the end of the buffer. */
static void seek(struct gn_stream *s)
{
	size_t at = 0;

	while (at < s->len && memcmp(s->buf + at, gn_prefix, min(s->len - at, GN_PREFIX_SIZE)) != 0) {
		at++;
	}
	drop(s, at);
}

/* How many bytes the packet at the start of the buffer needs, as far as can be
 * told by now, or 0 if it cannot be one. */
static size_t needed(const struct gn_stream *s)
{
	const uint8_t *packet = s->buf + GN_PREFIX_SIZE;
	size_t need = GN_PREFIX_SIZE + GN_PACKET_MIN;

	if (s->len >= GN_PREFIX_SIZE + 2) {
		need += (size_t)(packet[0] << 8 | packet[1]);
	}
	if (s->len >= GN_PREFIX_SIZE + GN_HEADER_SIZE && (packet[GN_HEADER_SIZE - 1] & 0x80)) {
		need += GN_SIGNATURE_SIZE;
	}
	return need <= sizeof(s->buf) ? need : 0;
}

void gn_stream_init(struct gn_stream *s)
{
	s->len = 0;
	s->taken = 0;
	s->idle = false;
}

void gn_stream_push(struct gn_stream *s, uint8_t byte)
{
	drop(s, s->taken);
	s->taken = 0;
	s->idle = false;
	if (s->len == sizeof(s->buf)) {
		drop(s, 1); /* only if the caller does not call gn_stream_next() */
	}
	s->buf[s->len++] = byte;
}

void gn_stream_idle(struct gn_stream *s)
{
	s->idle = true;
}

bool gn_stream_next(struct gn_stream *s, struct gn_packet *pkt)
{
	drop(s, s->taken);
	s->taken = 0;

	for (seek(s); s->len > 0; drop(s, 1), seek(s)) {
		const size_t need = needed(s);

		if (need == 0) {
			continue;
		}
		if (s->len < need) {
			if (s->idle) {
				continue;
			}
			return false;
		}
		if (gn_packet_decode(pkt, s->buf + GN_PREFIX_SIZE, need - GN_PREFIX_SIZE) == 0) {
			s->taken = (uint16_t)need;
			return true;
		}
	}
	return false;
}
