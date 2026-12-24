/* SPDX-License-Identifier: GPL-3.0-only */
#include "text.h"

#include <string.h>

uint32_t gn_text_next(const uint8_t **p, const uint8_t *end)
{
	const uint8_t first = *(*p)++;
	const int more = first < 0x80 ? 0 : first < 0xC2 ? -1 : first < 0xE0 ? 1 : first < 0xF0 ? 2 : first < 0xF5 ? 3 : -1;
	uint32_t c;

	if (more == 0) {
		return first;
	}
	if (more < 0 || end - *p < more) {
		return 0xFFFD;
	}
	c = first & (0x3Fu >> more);
	for (int i = 0; i < more; i++) {
		if (((*p)[i] & 0xC0) != 0x80) {
			return 0xFFFD;
		}
		c = c << 6 | ((*p)[i] & 0x3Fu);
	}
	if ((more == 2 && (c < 0x800 || (c >= 0xD800 && c < 0xE000))) || (more == 3 && (c < 0x10000 || c > 0x10FFFF))) {
		return 0xFFFD;
	}
	*p += more;
	return c;
}

size_t gn_text_put(uint8_t *to, uint32_t c)
{
	const size_t len = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;

	if (len == 1) {
		to[0] = (uint8_t)c;
		return 1;
	}
	for (size_t i = len - 1; i > 0; i--) {
		to[i] = (uint8_t)(0x80 | (c & 0x3F));
		c >>= 6;
	}
	to[0] = (uint8_t)(0xF00u >> len | c);
	return len;
}

uint8_t gn_text_cell(uint32_t c)
{
	static const struct {
		uint16_t character;
		uint8_t cell;
	} other[] = {{0x11E, 0xD0},  {0x11F, 0xF0},  {0x130, 0xDD},  {0x131, 0xFD},  {0x15E, 0xDE},  {0x15F, 0xFE},
		     {0x2013, '-'},  {0x2014, '-'},  {0x2018, '\''}, {0x2019, '\''}, {0x201C, '"'},  {0x201D, '"'},
		     {0x2026, '.'}};

	if (c < 0x20 || c == 0x7F || c == 0xA0 || c == 0xAD) {
		return ' ';
	}
	for (size_t i = 0; i < sizeof(other) / sizeof(other[0]); i++) {
		if (other[i].character == c) {
			return other[i].cell;
		}
	}
	/* These six of ISO 8859-1 are not in ISO 8859-9. */
	if (c == 0xD0 || c == 0xF0 || c == 0xDD || c == 0xFD || c == 0xDE || c == 0xFE) {
		return '?';
	}
	if (c >= 0x2500 && c < 0x25A0) { /* lines and blocks, which applications draw with */
		return c >= 0x2580 ? '#' : c == 0x2550 ? '=' : c == 0x2551 || c == 0x2502 || c == 0x2503 ? '|' :
		       c <= 0x2501 ? '-' : '+';
	}
	return c < 0x7F || (c > 0xA0 && c < 0x100) ? (uint8_t)c : '?';
}

uint8_t gn_text_rank(uint32_t character)
{
	const uint8_t cell = gn_text_cell(character);
	uint8_t c = cell;

	switch (cell) {
	case 0xDD: /* capital i with a dot */
		return 'i' * 2 - 0x60;
	case 0xFD: /* i without a dot comes before the one with it */
		return 'i' * 2 - 0x61;
	case 0xC7: case 0xE7:
		return 'c' * 2 - 0x5F;
	case 0xD0: case 0xF0:
		return 'g' * 2 - 0x5F;
	case 0xD6: case 0xF6:
		return 'o' * 2 - 0x5F;
	case 0xDE: case 0xFE:
		return 's' * 2 - 0x5F;
	case 0xDC: case 0xFC:
		return 'u' * 2 - 0x5F;
	default:
		break;
	}
	if (c >= 0xC0) {
		/* From 0xC0 on; capitals and small ones are 0x20 apart. */
		static const char letters[] = "aaaaaaaceeeeiiiignooooo.ouuuuiss";

		c = (uint8_t)letters[c & 0x1F];
	}
	if (c >= 'A' && c <= 'Z') {
		c = (uint8_t)(c + 0x20);
	}
	return c >= 'a' && c <= 'z' ? (uint8_t)(c * 2 - 0x60) : c < 0x60 ? c : 0x60;
}

/* --------------------------- addresses and dates -------------------------- */

size_t gn_text_address(char *to, struct gn_addr addr)
{
	size_t n = 0;

	for (int i = 0; i < GN_ADDR_SIZE; i++) {
		const uint8_t b = addr.b[i];

		if (i) {
			to[n++] = '.';
		}
		if (b >= 100) {
			to[n++] = (char)('0' + b / 100);
		}
		to[n++] = (char)('0' + b / 10 % 10);
		to[n++] = (char)('0' + b % 10);
	}
	to[n] = 0;
	return n;
}

/* Up to `most` digits at text[*at]; -1 if there is none. */
static int number(const uint8_t *text, size_t len, size_t *at, int most)
{
	int value = -1;

	for (; most && *at < len && text[*at] >= '0' && text[*at] <= '9'; most--) {
		value = (value < 0 ? 0 : value * 10) + text[(*at)++] - '0';
	}
	return value;
}

bool gn_text_to_address(const uint8_t *text, size_t len, struct gn_addr *addr)
{
	size_t at = 0;
	unsigned all = 0xFF, any = 0;

	for (int i = 0; i < GN_ADDR_SIZE; i++) {
		int value;

		if (i && (at >= len || text[at++] != '.')) {
			return false;
		}
		value = number(text, len, &at, 3);
		if (value < 0 || value > 255) {
			return false;
		}
		addr->b[i] = (uint8_t)value;
		all &= (unsigned)value;
		any |= (unsigned)value;
	}
	return at == len && all != 0xFF && any;
}

static bool leap(unsigned year)
{
	return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static unsigned days_in(unsigned year, unsigned month)
{
	return month == 2 ? 28u + leap(year) : 30u + ((month + (month > 7)) & 1);
}

struct gn_date gn_text_date(uint32_t time)
{
	uint32_t days = time / 86400;
	struct gn_date d = {1970, 1, 1, (uint8_t)(time % 86400 / 3600), (uint8_t)(time % 3600 / 60), (uint8_t)((days + 3) % 7)};

	while (days >= 365u + leap(d.year)) {
		days -= 365u + leap(d.year++);
	}
	while (days >= days_in(d.year, d.month)) {
		days -= days_in(d.year, d.month++);
	}
	d.day = (uint8_t)(days + 1);
	return d;
}

uint32_t gn_text_to_time(const uint8_t *text, size_t len)
{
	static const char between[] = "-- :";
	size_t at = 0;
	int v[5];
	uint32_t days = 0;

	for (int i = 0; i < 5; i++) {
		if (i && (at >= len || text[at++] != (uint8_t)between[i - 1])) {
			return 0;
		}
		v[i] = number(text, len, &at, i ? 2 : 4);
	}
	if (at != len || v[0] < 2026 || v[0] > 2099 || v[1] < 1 || v[1] > 12 || v[2] < 1 ||
	    v[2] > (int)days_in((unsigned)v[0], (unsigned)v[1]) || v[3] < 0 || v[3] > 23 || v[4] < 0 || v[4] > 59) {
		return 0;
	}
	for (unsigned y = 1970; y < (unsigned)v[0]; y++) {
		days += 365u + leap(y);
	}
	for (unsigned m = 1; m < (unsigned)v[1]; m++) {
		days += days_in((unsigned)v[0], m);
	}
	return (days + (uint32_t)v[2] - 1) * 86400 + (uint32_t)v[3] * 3600 + (uint32_t)v[4] * 60;
}
