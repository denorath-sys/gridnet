/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef GRIDNET_CRC16_H
#define GRIDNET_CRC16_H

#include <stddef.h>
#include <stdint.h>

/* CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF. "123456789" gives 0x29B1. */
uint16_t gn_crc16(const uint8_t *data, size_t len);

#endif
