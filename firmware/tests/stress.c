/* SPDX-License-Identifier: GPL-3.0-only */
/* Random and damaged input for the packet code, meant to run under the address
 * and undefined-behaviour sanitizers. Buffers are allocated at their exact size
 * so that reading one byte too many is caught. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crc16.h"
#include "stream.h"

static uint32_t state = 1;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

static size_t random_packet(uint8_t *out)
{
	uint8_t bytes[GN_PACKET_MAX];
	const bool is_signed = rnd(2);
	struct gn_packet pkt = {.seq = state, .type = (uint8_t)(1 + rnd(7)), .relayed = rnd(2)};

	for (size_t i = 0; i < sizeof(bytes); i++) {
		/* Plenty of AA and 55, to look like the start of a packet. */
		bytes[i] = rnd(3) ? (rnd(4) ? 0xAA : 0x55) : (uint8_t)rnd(256);
	}
	pkt.payload = bytes;
	pkt.payload_len = (uint8_t)rnd((is_signed ? GN_SIGNED_PAYLOAD_MAX : GN_PAYLOAD_MAX) + 1);
	pkt.signature = is_signed ? bytes + pkt.payload_len : NULL;

	const int len = gn_packet_encode(&pkt, out, GN_PACKET_MAX);
	assert(len > 0);
	return (size_t)len;
}

/* Touch everything the packet claims to contain. */
static unsigned touch(const struct gn_packet *pkt)
{
	unsigned sum = 0;

	for (size_t i = 0; i < pkt->payload_len; i++) {
		sum += pkt->payload[i];
	}
	for (size_t i = 0; pkt->signature && i < GN_SIGNATURE_SIZE; i++) {
		sum += pkt->signature[i];
	}
	return sum;
}

static void test_datagrams(void)
{
	unsigned accepted = 0;
	volatile unsigned sink = 0;

	for (int i = 0; i < 300000; i++) {
		uint8_t packet[GN_PACKET_MAX];
		size_t len = random_packet(packet);
		uint8_t *exact = malloc(GN_PACKET_MAX + 40);
		assert(exact);

		memcpy(exact, packet, len);
		const uint32_t damage = rnd(4);
		if (damage == 1) {
			exact[rnd((uint32_t)len)] ^= (uint8_t)(1 + rnd(255));
		} else if (damage == 2) {
			len = rnd((uint32_t)len);
		} else if (damage == 3) {
			memset(exact + len, (int)rnd(256), 40);
			len += 1 + rnd(39);
		}
		if (damage && len >= GN_PACKET_MIN) {
			/* Get past the CRC, so that the checks behind it are tried too. */
			const uint16_t crc = gn_crc16(exact, len - 2);
			exact[len - 2] = (uint8_t)(crc >> 8);
			exact[len - 1] = (uint8_t)crc;
		}
		exact = realloc(exact, len ? len : 1);
		assert(exact);

		struct gn_packet pkt;
		if (gn_packet_decode(&pkt, exact, len) == 0) {
			uint8_t again[GN_PACKET_MAX];

			accepted++;
			sink += touch(&pkt);
			assert(gn_packet_encode(&pkt, again, sizeof(again)) == (int)len);
			assert(memcmp(again, exact, len) == 0);
		} else {
			assert(damage);
		}
		free(exact);
	}
	assert(accepted > 75000);
}

static void test_small_output(void)
{
	uint8_t packet[GN_PACKET_MAX];
	struct gn_packet pkt;

	for (int i = 0; i < 2000; i++) {
		const size_t len = random_packet(packet);
		const size_t size = rnd((uint32_t)len);
		uint8_t *out = malloc(size ? size : 1);

		assert(out && gn_packet_decode(&pkt, packet, len) == 0);
		assert(gn_packet_encode(&pkt, out, size) == GN_ERR_SPACE);
		free(out);
	}
}

static void test_noise_on_a_stream(void)
{
	struct gn_stream *s = malloc(sizeof(*s));
	volatile unsigned sink = 0;
	struct gn_packet pkt;
	bool careless = false; /* a caller that does not fetch its packets */

	assert(s);
	gn_stream_init(s);
	for (int i = 0; i < 3000000; i++) {
		gn_stream_push(s, rnd(4) ? (rnd(4) ? 0xAA : 0x55) : (uint8_t)rnd(256));
		if (rnd(5000) == 0) {
			gn_stream_idle(s);
		}
		if (rnd(1000) == 0) {
			careless = !careless;
		}
		if (!careless) {
			while (gn_stream_next(s, &pkt)) {
				sink += touch(&pkt);
			}
		}
	}
	free(s);
}

int main(void)
{
	assert(gn_crc16((const uint8_t *)"123456789", 9) == 0x29B1);
	test_datagrams();
	test_small_output();
	test_noise_on_a_stream();
	puts("stress: ok");
	return 0;
}
