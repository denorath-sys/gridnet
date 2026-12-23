/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * GRIDNET packets on the wire. The specification is docs/protocol.md; the
 * reference is tools/protocol-sim, and firmware/tests holds this to it.
 *
 *   [LEN 2] [SRC 4] [DST 4] [NEXT 4] [SEQ 4] [TYPE 1] [PAYLOAD] [SIG 64?] [CRC 2]
 *
 * Plain C99, no RTOS, no allocation, no globals. Decoding does not copy: a
 * packet points into the buffer it came from.
 *
 * This says whether a packet is well-formed, never whether to believe it.
 */
#ifndef GRIDNET_PACKET_H
#define GRIDNET_PACKET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GN_ADDR_SIZE 4
#define GN_HEADER_SIZE 19 /* LEN through TYPE */
#define GN_CRC_SIZE 2
#define GN_SIGNATURE_SIZE 64

/* The most the ST7580 delivers in one PHY_DataIndication (UM0932 table 39). */
#define GN_PACKET_MAX 251
#define GN_PACKET_MIN (GN_HEADER_SIZE + GN_CRC_SIZE)
#define GN_PAYLOAD_MAX (GN_PACKET_MAX - GN_PACKET_MIN) /* 230 */
#define GN_SIGNED_PAYLOAD_MAX (GN_PAYLOAD_MAX - GN_SIGNATURE_SIZE) /* 166 */

enum gn_type {
	GN_MSG = 0x01,
	GN_ACK = 0x02,
	GN_BROADCAST = 0x03,
	GN_ROUTE = 0x04,
	GN_IDENT = 0x05,
	GN_IDENT_REQ = 0x06,
	GN_BEACON = 0x07,
	GN_APP_DATA = 0x10,
	GN_GAME_STATE = 0x11,
	GN_GAME_ACTION = 0x12,
};

enum gn_error {
	GN_ERR_LENGTH = -1, /* too short, too long, or LEN disagrees with the size */
	GN_ERR_CRC = -2,
	GN_ERR_TYPE = -3,  /* well-formed, of a type we do not know */
	GN_ERR_SPACE = -4, /* the caller's buffer is too small */
};

struct gn_addr {
	uint8_t b[GN_ADDR_SIZE];
};

struct gn_packet {
	struct gn_addr src;
	struct gn_addr dst;
	struct gn_addr next; /* who acts on this hop; all FF for a flood */
	uint32_t seq;
	uint8_t type; /* enum gn_type, without the flag bits */
	bool relayed;
	uint8_t payload_len;
	const uint8_t *payload;   /* may be NULL if payload_len is 0 */
	const uint8_t *signature; /* GN_SIGNATURE_SIZE bytes, or NULL */
};

/* Write `pkt` to `out`. Returns its size, or an enum gn_error. The payload and
 * the signature may already be in `out`, where they belong. */
int gn_packet_encode(const struct gn_packet *pkt, uint8_t *out, size_t size);

/* Read the packet that fills exactly `len` bytes at `data`. Returns 0 or an
 * enum gn_error, and leaves *pkt alone in the latter case. */
int gn_packet_decode(struct gn_packet *pkt, const uint8_t *data, size_t len);

/* Turn an encoded, valid packet into the copy a relay transmits: RELAYED set,
 * NEXT replaced, CRC redone. Nothing a signature covers changes. */
void gn_packet_relay(uint8_t *data, size_t len, struct gn_addr next);

/* Write the bytes a signature covers: LEN, SRC, DST, SEQ, TYPE with SIGNED set
 * and RELAYED clear, PAYLOAD. NEXT is left out because relays rewrite it.
 * Returns their number, or an enum gn_error. */
#define GN_SIGNED_CONTENT_MAX (GN_HEADER_SIZE - GN_ADDR_SIZE + GN_SIGNED_PAYLOAD_MAX)
int gn_packet_signed_content(const struct gn_packet *pkt, uint8_t *out, size_t size);

#endif
