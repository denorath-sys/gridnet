/* SPDX-License-Identifier: GPL-3.0-only */
#include "packet.h"

#include <string.h>

#include "crc16.h"

#define FLAG_SIGNED 0x80
#define FLAG_RELAYED 0x40
#define TYPE_MASK 0x3F

enum { OFF_LEN = 0, OFF_SRC = 2, OFF_DST = 6, OFF_NEXT = 10, OFF_SEQ = 14, OFF_TYPE = 18 };

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)(p[0] << 8 | p[1]);
}

static void put32(uint8_t *p, uint32_t v)
{
	put16(p, (uint16_t)(v >> 16));
	put16(p + 2, (uint16_t)v);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)get16(p) << 16 | get16(p + 2);
}

static bool known_type(uint8_t type)
{
	return (type >= GN_MSG && type <= GN_BEACON) || (type >= GN_APP_DATA && type <= GN_GAME_ACTION);
}

static size_t payload_limit(bool is_signed)
{
	return is_signed ? GN_SIGNED_PAYLOAD_MAX : GN_PAYLOAD_MAX;
}

int gn_packet_encode(const struct gn_packet *pkt, uint8_t *out, size_t size)
{
	const size_t sig_len = pkt->signature ? GN_SIGNATURE_SIZE : 0;
	const size_t body = GN_HEADER_SIZE + pkt->payload_len + sig_len;

	if (!known_type(pkt->type)) {
		return GN_ERR_TYPE;
	}
	if (pkt->payload_len > payload_limit(pkt->signature != NULL)) {
		return GN_ERR_LENGTH;
	}
	if (size < body + GN_CRC_SIZE) {
		return GN_ERR_SPACE;
	}

	put16(out + OFF_LEN, pkt->payload_len);
	memcpy(out + OFF_SRC, pkt->src.b, GN_ADDR_SIZE);
	memcpy(out + OFF_DST, pkt->dst.b, GN_ADDR_SIZE);
	memcpy(out + OFF_NEXT, pkt->next.b, GN_ADDR_SIZE);
	put32(out + OFF_SEQ, pkt->seq);
	out[OFF_TYPE] = (uint8_t)(pkt->type | (sig_len ? FLAG_SIGNED : 0) | (pkt->relayed ? FLAG_RELAYED : 0));
	if (pkt->payload_len) {
		memmove(out + GN_HEADER_SIZE, pkt->payload, pkt->payload_len);
	}
	if (sig_len) {
		memmove(out + GN_HEADER_SIZE + pkt->payload_len, pkt->signature, sig_len);
	}
	put16(out + body, gn_crc16(out, body));
	return (int)(body + GN_CRC_SIZE);
}

int gn_packet_decode(struct gn_packet *pkt, const uint8_t *data, size_t len)
{
	if (len < GN_PACKET_MIN || len > GN_PACKET_MAX) {
		return GN_ERR_LENGTH;
	}

	const size_t payload_len = get16(data + OFF_LEN);
	const uint8_t type = data[OFF_TYPE];
	const size_t sig_len = (type & FLAG_SIGNED) ? GN_SIGNATURE_SIZE : 0;

	if (GN_PACKET_MIN + payload_len + sig_len != len) {
		return GN_ERR_LENGTH;
	}
	if (gn_crc16(data, len - GN_CRC_SIZE) != get16(data + len - GN_CRC_SIZE)) {
		return GN_ERR_CRC;
	}
	if (!known_type(type & TYPE_MASK)) {
		return GN_ERR_TYPE;
	}

	memcpy(pkt->src.b, data + OFF_SRC, GN_ADDR_SIZE);
	memcpy(pkt->dst.b, data + OFF_DST, GN_ADDR_SIZE);
	memcpy(pkt->next.b, data + OFF_NEXT, GN_ADDR_SIZE);
	pkt->seq = get32(data + OFF_SEQ);
	pkt->type = type & TYPE_MASK;
	pkt->relayed = (type & FLAG_RELAYED) != 0;
	pkt->payload_len = (uint8_t)payload_len;
	pkt->payload = data + GN_HEADER_SIZE;
	pkt->signature = sig_len ? data + GN_HEADER_SIZE + payload_len : NULL;
	return 0;
}

void gn_packet_relay(uint8_t *data, size_t len, struct gn_addr next)
{
	data[OFF_TYPE] |= FLAG_RELAYED;
	memcpy(data + OFF_NEXT, next.b, GN_ADDR_SIZE);
	put16(data + len - GN_CRC_SIZE, gn_crc16(data, len - GN_CRC_SIZE));
}

int gn_packet_signed_content(const struct gn_packet *pkt, uint8_t *out, size_t size)
{
	const size_t header = GN_HEADER_SIZE - GN_ADDR_SIZE;

	if (pkt->payload_len > GN_SIGNED_PAYLOAD_MAX) {
		return GN_ERR_LENGTH;
	}
	if (size < header + pkt->payload_len) {
		return GN_ERR_SPACE;
	}
	put16(out, pkt->payload_len);
	memcpy(out + 2, pkt->src.b, GN_ADDR_SIZE);
	memcpy(out + 6, pkt->dst.b, GN_ADDR_SIZE);
	put32(out + 10, pkt->seq);
	out[14] = pkt->type | FLAG_SIGNED;
	if (pkt->payload_len) {
		memcpy(out + header, pkt->payload, pkt->payload_len);
	}
	return (int)(header + pkt->payload_len);
}
