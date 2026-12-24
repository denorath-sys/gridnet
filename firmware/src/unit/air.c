/* SPDX-License-Identifier: GPL-3.0-only */
#include "air.h"

#include <string.h>

#include "../protocol/crc16.h"

#define PATIENCE 1000 /* ms for one frame */

size_t gn_air_unwrap(const uint8_t *frame, size_t len, uint8_t *out)
{
	uint16_t crc;

	if (len < GN_PACKET_MIN - GN_CRC_SIZE || len > GN_AIR_MAX || frame[0]) { /* LEN is below 256 */
		return 0;
	}
	memcpy(out, frame, len);
	crc = gn_crc16(out, len);
	out[len] = (uint8_t)(crc >> 8);
	out[len + 1] = (uint8_t)crc;
	return len + GN_CRC_SIZE;
}

bool gn_air_add(struct gn_air *a, const uint8_t *packet, size_t len, struct gn_claim claim)
{
	const unsigned at = ((unsigned)a->from + a->count) % GN_AIR_WAITING;

	if (a->count == GN_AIR_WAITING) {
		a->dropped++;
		return false;
	}
	a->waiting[at].claim = claim;
	a->waiting[at].len = (uint8_t)(len - GN_CRC_SIZE);
	memcpy(a->waiting[at].data, packet, len - GN_CRC_SIZE);
	a->count++;
	return true;
}

void gn_air_drop(struct gn_air *a)
{
	if (a->count) {
		a->from = (uint8_t)((a->from + 1u) % GN_AIR_WAITING);
		a->count--;
	}
}

const uint8_t *gn_air_peek(struct gn_air *a, const struct gn_node *node, enum gn_interface iface, int64_t now,
			   size_t *len)
{
	while (a->count && !gn_node_still_wanted(node, iface, a->waiting[a->from].claim, now)) {
		gn_air_drop(a);
	}
	*len = a->waiting[a->from].len;
	return a->count ? a->waiting[a->from].data : NULL;
}

const uint8_t *gn_air_next(struct gn_air *a, const struct gn_node *node, enum gn_interface iface, int64_t now,
			   size_t *len)
{
	const uint8_t *frame;

	if (a->sending && now - a->since < PATIENCE) {
		return NULL;
	}
	frame = gn_air_peek(a, node, iface, now, len);
	a->sending = frame != NULL;
	if (frame) {
		a->since = now;
		gn_air_drop(a); /* what is in it stays until something is added */
	}
	return frame;
}

void gn_air_sent(struct gn_air *a)
{
	a->sending = false;
}

void gn_air_clear(struct gn_air *a)
{
	a->count = 0;
}

int64_t gn_air_due(const struct gn_air *a)
{
	return !a->count ? GN_NEVER : a->sending ? a->since + PATIENCE : INT64_MIN;
}
