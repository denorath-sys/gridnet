/* SPDX-License-Identifier: GPL-3.0-only */
/* Texts are UTF-8 (docs/protocol.md). The screen shows one byte for each character:
 * a cell, in ISO 8859-9, which has the letters of Western Europe and Turkey. */
#ifndef GRIDNET_TEXT_H
#define GRIDNET_TEXT_H

#include "../protocol/packet.h"

/* The character at *p, and *p moves on; *p < end. 0xFFFD for what is not UTF-8. */
uint32_t gn_text_next(const uint8_t **p, const uint8_t *end);
/* Its bytes; returns how many, at most 4. */
size_t gn_text_put(uint8_t *to, uint32_t character);
/* What the screen shows for it, never a control character. '?' if it has none. */
uint8_t gn_text_cell(uint32_t character);
/* For sorting names: a and A the same, c before ç before d. */
uint8_t gn_text_rank(uint32_t character);

/* "01.03.07.12", 15 bytes at most and a zero. */
size_t gn_text_address(char *to, struct gn_addr addr);
/* False if it is not one, nor one that anybody can have. */
bool gn_text_to_address(const uint8_t *text, size_t len, struct gn_addr *addr);

struct gn_date {
	uint16_t year;
	uint8_t month, day, hour, minute, weekday; /* 1-12, 1-31, 0-23, 0-59, 0 is Monday */
};
/* Seconds since 1970, in local time. */
struct gn_date gn_text_date(uint32_t time);
/* "2026-12-24 06:30"; 0 if that is no date from 2026 on. */
uint32_t gn_text_to_time(const uint8_t *text, size_t len);

#endif
