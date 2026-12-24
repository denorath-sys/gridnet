/* SPDX-License-Identifier: GPL-3.0-only */
#include "wire.h"

#include "../protocol/crc16.h"

void gn_wire_send(uint8_t *frame, size_t len, void (*write)(void *ctx, const uint8_t *data, size_t len), void *ctx)
{
	static const uint8_t zero = 0;
	const uint16_t crc = gn_crc16(frame, len);
	size_t from = 0;

	frame[len++] = (uint8_t)(crc >> 8);
	frame[len++] = (uint8_t)crc;
	write(ctx, &zero, 1);
	/* Each block is its length + 1 and that many bytes, and stands for them
	 * and a zero. The last one's zero does not count. At most 254 bytes, so
	 * no block is too long for that. */
	for (size_t i = 0; i <= len; i++) {
		if (i == len || frame[i] == 0) {
			const uint8_t code = (uint8_t)(i - from + 1);

			write(ctx, &code, 1);
			if (i > from) {
				write(ctx, frame + from, i - from);
			}
			from = i + 1;
		}
	}
	write(ctx, &zero, 1);
}

/* Undo COBS in place. 0 if it was not. */
static size_t decode(uint8_t *buf, size_t len)
{
	size_t out = 0;

	for (size_t i = 0; i < len;) {
		const size_t end = i + buf[i];

		if (end > len) {
			return 0;
		}
		if (i > 0) {
			buf[out++] = 0;
		}
		while (++i < end) {
			buf[out++] = buf[i];
		}
	}
	return out;
}

size_t gn_line_push(struct gn_line *line, uint8_t byte)
{
	size_t len;

	if (byte != 0) {
		if (line->len < sizeof(line->buf)) { /* or else the CRC will not fit */
			line->buf[line->len++] = byte;
		}
		return 0;
	}
	len = decode(line->buf, line->len);
	line->len = 0;
	if (len < 4 || gn_crc16(line->buf, len - 2) != (line->buf[len - 2] << 8 | line->buf[len - 1])) {
		return 0;
	}
	return len - 2;
}
