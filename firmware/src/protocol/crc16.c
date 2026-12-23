/* SPDX-License-Identifier: GPL-3.0-only */
#include "crc16.h"

/* Bit by bit, without a table: the longest packet takes 251 rounds, and the
 * powerline needs over 200 ms to deliver those bytes at 9600 bps. */
uint16_t gn_crc16(const uint8_t *data, size_t len)
{
	uint16_t crc = 0xFFFF;

	while (len--) {
		crc ^= (uint16_t)(*data++ << 8);
		for (int bit = 0; bit < 8; bit++) {
			crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
		}
	}
	return crc;
}
