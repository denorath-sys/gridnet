/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Packets on a link that is just a stream of bytes, such as the UART to the
 * ESP32-C3: each is preceded by AA AA AA 55. The powerline does not need this,
 * because the ST7580 has a preamble and a length of its own.
 *
 * Bytes get lost and noise looks like a preamble, so whatever turns out not to
 * be a packet is searched again for one that began inside it.
 *
 *     gn_stream_push(&s, byte);
 *     while (gn_stream_next(&s, &pkt)) {
 *             handle(&pkt);    // valid until the next call on s
 *     }
 */
#ifndef GRIDNET_STREAM_H
#define GRIDNET_STREAM_H

#include "packet.h"

#define GN_PREFIX_SIZE 4
extern const uint8_t gn_prefix[GN_PREFIX_SIZE];

struct gn_stream {
	uint16_t len;
	uint16_t taken; /* bytes of the packet handed out last */
	bool idle;
	uint8_t buf[GN_PREFIX_SIZE + GN_PACKET_MAX];
};

void gn_stream_init(struct gn_stream *s);
void gn_stream_push(struct gn_stream *s, uint8_t byte);

/* The line has gone quiet: whatever is still incomplete will stay so. Call
 * gn_stream_next() afterwards, as after a push. Without this, a packet that
 * follows a truncated one can wait until enough further bytes arrive. */
void gn_stream_idle(struct gn_stream *s);

bool gn_stream_next(struct gn_stream *s, struct gn_packet *pkt);

#endif
