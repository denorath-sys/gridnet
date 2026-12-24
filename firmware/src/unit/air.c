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

const uint8_t *gn_air_next(struct gn_air *a, const struct gn_node *node, enum gn_interface iface, int64_t now,
			   size_t *len)
{
	if (a->sending && now - a->since < PATIENCE) {
		return NULL;
	}
	a->sending = false;
	while (a->count) {
		const unsigned at = a->from;

		a->from = (uint8_t)((at + 1) % GN_AIR_WAITING);
		a->count--;
		if (gn_node_still_wanted(node, iface, a->waiting[at].claim, now)) {
			a->sending = true;
			a->since = now;
			*len = a->waiting[at].len;
			return a->waiting[at].data;
		}
	}
	return NULL;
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
