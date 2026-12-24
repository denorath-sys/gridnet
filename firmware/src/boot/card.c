/* SPDX-License-Identifier: GPL-3.0-only */
#include "card.h"

#include <string.h>

/* ----------------------------------- SD ----------------------------------- */

enum { IDLE = 1, ILLEGAL = 4 };

static uint8_t get(struct gn_card *c)
{
	return c->host->exchange(c->host->ctx, 0xFF);
}

static uint32_t get_long(struct gn_card *c)
{
	uint32_t v = 0;

	for (unsigned i = 0; i < 4; i++) {
		v = v << 8 | get(c);
	}
	return v;
}

static void let_go(struct gn_card *c)
{
	c->host->select(c->host->ctx, false);
	get(c); /* it lets go of its line with the next clock */
}

/* Leaves the card selected. 0xFF if it does not answer. */
static uint8_t command(struct gn_card *c, uint8_t number, uint32_t argument)
{
	const uint8_t bytes[5] = {(uint8_t)(0x40 | number), (uint8_t)(argument >> 24), (uint8_t)(argument >> 16),
				  (uint8_t)(argument >> 8), (uint8_t)argument};
	uint8_t crc = 0, answer = 0xFF;

	let_go(c);
	c->host->select(c->host->ctx, true);
	get(c);
	for (unsigned i = 0; i < 5; i++) {
		c->host->exchange(c->host->ctx, bytes[i]);
		crc ^= bytes[i];
		for (unsigned k = 0; k < 8; k++) {
			crc = (uint8_t)(crc & 0x80 ? crc << 1 ^ 0x12 : crc << 1);
		}
	}
	c->host->exchange(c->host->ctx, crc | 1);
	for (unsigned i = 0; i < 10 && answer & 0x80; i++) {
		answer = get(c);
	}
	return answer;
}

static bool start(struct gn_card *c)
{
	uint8_t answer = 0xFF;
	bool second;

	c->host->speed(c->host->ctx, false);
	c->host->select(c->host->ctx, false);
	for (unsigned i = 0; i < 10; i++) {
		get(c);
	}
	for (unsigned i = 0; i < 5 && answer != IDLE; i++) {
		answer = command(c, 0, 0);
	}
	if (answer != IDLE) {
		return false;
	}
	/* Cards of the first version do not know this question. */
	answer = command(c, 8, 0x1AA);
	second = !(answer & ILLEGAL);
	if (second && (answer != IDLE || (get_long(c) & 0xFFF) != 0x1AA)) {
		return false;
	}
	for (unsigned ms = 0;; ms++) {
		answer = command(c, 55, 0);
		if (answer <= IDLE) {
			answer = command(c, 41, second ? 0x40000000 : 0);
		}
		if (!answer) {
			break;
		}
		if (answer != IDLE || ms == 1000) {
			return false;
		}
		c->host->wait_ms(c->host->ctx);
	}
	if (second) {
		if (command(c, 58, 0)) {
			return false;
		}
		c->by_sector = get_long(c) >> 30 & 1;
	}
	if (!c->by_sector && command(c, 16, GN_SECTOR)) {
		return false;
	}
	let_go(c);
	c->host->speed(c->host->ctx, true);
	return true;
}

static bool read_once(struct gn_card *c, uint32_t sector, uint8_t *data)
{
	uint16_t crc = 0;
	uint8_t token = 0xFF;

	if (command(c, 17, c->by_sector ? sector : sector * GN_SECTOR)) {
		return false;
	}
	for (unsigned i = 0; token == 0xFF && i < 300 * 64; i++) {
		token = get(c);
		if (token == 0xFF && i % 64 == 63) {
			c->host->wait_ms(c->host->ctx);
		}
	}
	if (token != 0xFE) {
		return false;
	}
	for (unsigned i = 0; i < GN_SECTOR + 2; i++) {
		const uint8_t byte = get(c);

		if (i < GN_SECTOR) {
			data[i] = byte;
		}
		crc = (uint16_t)(crc >> 8 | crc << 8);
		crc ^= byte;
		crc = (uint16_t)(crc ^ (crc & 0xFF) >> 4);
		crc = (uint16_t)(crc ^ crc << 12);
		crc = (uint16_t)(crc ^ (crc & 0xFF) << 5);
	}
	return !crc;
}

static bool read_sector(struct gn_card *c, uint32_t sector, uint8_t *data)
{
	bool ok = false;

	for (unsigned i = 0; i < 3 && !ok; i++) {
		ok = read_once(c, sector, data);
		let_go(c);
	}
	return ok;
}

/* ----------------------------------- FAT ---------------------------------- */

static uint32_t number(const uint8_t *p, unsigned bytes)
{
	uint32_t v = 0;

	while (bytes--) {
		v = v << 8 | p[bytes];
	}
	return v;
}

/* Is the sector in `table` the first of a file system that we can read? */
static bool understand(struct gn_card *c, uint32_t start)
{
	const uint8_t *p = c->table;
	const uint32_t reserved = number(p + 14, 2), copies = p[16], entries = number(p + 17, 2);
	const uint32_t sectors = number(p + 19, 2) ? number(p + 19, 2) : number(p + 32, 4);
	const uint32_t size = number(p + 22, 2) ? number(p + 22, 2) : number(p + 36, 4);
	uint32_t before;

	c->in_cluster = p[13];
	if (number(p + 510, 2) != 0xAA55 || number(p + 11, 2) != GN_SECTOR || !c->in_cluster ||
	    c->in_cluster & (c->in_cluster - 1) || !reserved || copies < 1 || copies > 2 || !size || size > 0x200000) {
		return false;
	}
	c->root_sectors = (entries + 15) / 16;
	before = reserved + copies * size + c->root_sectors;
	if (sectors <= before) {
		return false;
	}
	c->fat = start + reserved;
	c->data = start + before;
	c->clusters = (sectors - before) / c->in_cluster;
	c->wide = c->clusters >= 65525;
	c->root = c->wide ? number(p + 44, 4) : c->data - c->root_sectors;
	return c->clusters >= 4085 && c->wide == !entries; /* smaller ones have FAT12 */
}

static bool find_files(struct gn_card *c)
{
	uint32_t start[4];

	if (!read_sector(c, 0, c->table)) {
		return false;
	}
	if (understand(c, 0)) {
		return true;
	}
	if (number(c->table + 510, 2) != 0xAA55) {
		return false;
	}
	for (unsigned i = 0; i < 4; i++) {
		start[i] = number(c->table + 446 + 16 * i + 8, 4);
	}
	for (unsigned i = 0; i < 4; i++) {
		if (start[i] && read_sector(c, start[i], c->table) && understand(c, start[i])) {
			return true;
		}
	}
	return false;
}

static bool is_cluster(const struct gn_card *c, uint32_t n)
{
	return n >= 2 && n - 2 < c->clusters;
}

/* The cluster after this one, or something that is none. */
static bool next(struct gn_card *c, uint32_t *n)
{
	const unsigned bytes = c->wide ? 4 : 2;
	const uint32_t sector = c->fat + *n / (GN_SECTOR / bytes);

	if (c->table_at != sector) {
		c->table_at = 0;
		if (!read_sector(c, sector, c->table)) {
			return false;
		}
		c->table_at = sector;
	}
	*n = number(c->table + *n % (GN_SECTOR / bytes) * bytes, bytes) & 0x0FFFFFFF;
	return true;
}

bool gn_card_open(struct gn_card *c, const struct gn_card_host *host, uint32_t *size)
{
	uint32_t cluster;

	memset(c, 0, sizeof(*c));
	c->host = host;
	if (!start(c) || !find_files(c)) {
		return false;
	}
	/* A directory has 65536 entries at most, so one that goes round in a circle ends, too. */
	cluster = c->root;
	for (uint32_t i = 0; i < 65536 / 16; i++) {
		const uint32_t in = i % c->in_cluster;
		uint32_t sector = c->root + i;

		if (!c->wide && i == c->root_sectors) {
			return false;
		}
		if (c->wide) {
			if (i && !in && !next(c, &cluster)) {
				return false;
			}
			if (!is_cluster(c, cluster)) {
				return false;
			}
			sector = c->data + (cluster - 2) * c->in_cluster + in;
		}
		c->table_at = 0;
		if (!read_sector(c, sector, c->table)) {
			return false;
		}
		for (const uint8_t *e = c->table; e < c->table + GN_SECTOR; e += 32) {
			if (!*e) {
				return false;
			}
			if (!memcmp(e, "GRIDNET BIN", 11) && !(e[11] & 0x18)) { /* no directory, no name of a card */
				c->first = c->at = number(e + 26, 2) | (c->wide ? number(e + 20, 2) << 16 : 0);
				*size = number(e + 28, 4);
				return true;
			}
		}
	}
	return false;
}

bool gn_card_read(struct gn_card *c, uint32_t n, uint8_t data[GN_SECTOR])
{
	const uint32_t index = n / c->in_cluster;

	if (index < c->index) {
		c->index = 0;
		c->at = c->first;
	}
	for (; c->index < index; c->index++) {
		if (!is_cluster(c, c->at) || !next(c, &c->at)) {
			return false;
		}
	}
	return is_cluster(c, c->at) && read_sector(c, c->data + (c->at - 2) * c->in_cluster + n % c->in_cluster, data);
}
