/* SPDX-License-Identifier: GPL-3.0-only */
/* A stand-in for an SD card, byte by byte as on its wires in SPI mode, and FAT file systems
 * to put on it. The program stops if the card is used in a way that its specification
 * forbids. Whoever includes this has rnd() and fail(). */
#ifndef SDCARD_H
#define SDCARD_H
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rnd(uint32_t below);
static void fail(const char *why, ...) __attribute__((noreturn, format(printf, 1, 2)));

/* --------------------------------- SD card -------------------------------- */

static struct {
	uint8_t (*data)[512];
	uint32_t size; /* sectors */
	bool old;      /* of the first version: it counts in bytes */
	unsigned fails; /* so many of 1000 sectors are read wrong */
	uint8_t in[6], out[1100];
	unsigned in_len, out_len, out_at;
	unsigned wakes; /* questions until it has started */
	bool there, on, app, ready, many, sized;
	uint32_t next;
	unsigned long sectors;
	unsigned clocks; /* while it is not selected */
} sd;

static uint8_t crc7(const uint8_t *p, unsigned n)
{
	uint8_t crc = 0;

	while (n--) {
		uint8_t b = *p++;

		for (int i = 0; i < 8; i++, b = (uint8_t)(b << 1)) {
			crc = (uint8_t)(crc << 1);
			if ((b ^ crc) & 0x80) {
				crc ^= 9;
			}
		}
	}
	return (uint8_t)(crc << 1 | 1);
}

static void sd_out(const uint8_t *p, unsigned n)
{
	memcpy(sd.out + sd.out_len, p, n);
	sd.out_len += n;
}

static void sd_block(const uint8_t *p, unsigned n)
{
	uint16_t crc = 0;

	for (unsigned i = 0; i < n; i++) {
		crc ^= (uint16_t)(p[i] << 8);
		for (int k = 0; k < 8; k++) {
			crc = (uint16_t)(crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1);
		}
	}
	sd_out((const uint8_t[]){0xFF, 0xFF, 0xFF, 0xFE}, 4);
	sd_out(p, n);
	sd_out((const uint8_t[]){(uint8_t)(crc >> 8), (uint8_t)crc}, 2);
}

static void sd_sector(void)
{
	const unsigned before = sd.out_len;

	if (sd.next >= sd.size) {
		sd.out[sd.out_len++] = 0x08; /* out of range */
		sd.many = false;
		return;
	}
	sd_block(sd.data[sd.next++], 512);
	if (rnd(1000) < sd.fails) {
		sd.out[before + 4 + rnd(512)] ^= (uint8_t)(1 + rnd(255));
	}
	sd.sectors++;
}

static void sd_command(void)
{
	const uint32_t argument = (uint32_t)sd.in[1] << 24 | (uint32_t)sd.in[2] << 16 | (uint32_t)sd.in[3] << 8 | sd.in[4];
	const unsigned command = sd.in[0] & 0x3F;
	const uint8_t idle = !sd.ready;
	const bool app = sd.app;

	if (crc7(sd.in, 5) != sd.in[5]) {
		fail("card: wrong check sum of command %u", command);
	}
	sd.app = false;
	sd.many = false;
	sd.out_at = sd.out_len = 0;
	sd_out((const uint8_t[]){0xFF, idle}, 2);
	if (!sd.on && command) {
		sd.out_len = 0;
		return;
	}
	switch (command | (app ? 0x100u : 0)) {
	case 0:
		if (sd.clocks < 74) {
			fail("card: only %u clocks before the first command", sd.clocks);
		}
		sd.on = true;
		sd.ready = sd.sized = false;
		sd.wakes = 3;
		sd.out[1] = 1;
		break;
	case 8:
		if (sd.old) {
			sd.out[1] = 5;
			break;
		}
		sd_out((const uint8_t[]){0, 0, 1, sd.in[4]}, 4);
		break;
	case 9:
		{
			uint8_t csd[16] = {0x40, 0x0E, 0, 0x32, 0x5B, 0x59, 0, 0, 0, 0, 0x7F, 0x80, 0x0A, 0x40, 0, 0};
			const uint32_t size = sd.size / 1024 - 1;

			csd[7] = (uint8_t)(size >> 16);
			csd[8] = (uint8_t)(size >> 8);
			csd[9] = (uint8_t)size;
			csd[15] = crc7(csd, 15);
			sd_block(csd, 16);
		}
		break;
	case 10:
		{
			uint8_t cid[16] = {3, 'S', 'D', 'T', 'E', 'S', 'T', '1', 0x10, 1, 2, 3, 4, 1, 0x6A, 0};

			cid[15] = crc7(cid, 15);
			sd_block(cid, 16);
		}
		break;
	case 12:
		break;
	case 13:
	case 0x10D:
		sd_out((const uint8_t[]){0}, 1);
		if (app) {
			sd_block((const uint8_t[64]){0}, 64);
		}
		break;
	case 16:
		sd.sized = argument == 512;
		break;
	case 59:
		break;
	case 17:
	case 18:
		if (sd.old && (!sd.sized || argument % 512)) {
			fail("card: byte %u", argument);
		}
		sd.next = sd.old ? argument / 512 : argument;
		sd_sector();
		sd.many = command == 18;
		break;
	case 55:
	case 0x137:
		sd.app = true;
		break;
	case 58:
		sd_out(sd.ready ? (const uint8_t[]){sd.old ? 0x80 : 0xC0, 0xFF, 0x80, 0} : (const uint8_t[]){0, 0xFF, 0x80, 0}, 4);
		break;
	case 0x129:
		if (!app || (!sd.old && !(argument >> 30 & 1))) {
			fail("card: started as an old one");
		}
		sd.ready = sd.ready || !sd.wakes || !--sd.wakes;
		sd.out[1] = !sd.ready;
		break;
	case 0x133:
		sd_block((const uint8_t[]){2, 0x35, 0x80, 0, 0, 0, 0, 0}, 8);
		break;
	case 6:
		sd_block((const uint8_t[64]){0, 100, [13] = 3, [16] = 0}, 64);
		break;
	default:
		fail("card: command %u%s", command, app ? " for applications" : "");
	}
}

static uint8_t sd_byte(uint8_t in)
{
	uint8_t out = 0xFF;

	if (!sd.there) {
		sd.on = false;
		return 0xFF;
	}
	if (sd.out_at < sd.out_len) {
		out = sd.out[sd.out_at++];
		if (sd.out_at == sd.out_len && sd.many) {
			sd.out_at = sd.out_len = 0;
			sd_sector();
		}
	}
	if (sd.in_len || (in & 0xC0) == 0x40) {
		sd.in[sd.in_len++] = in;
		if (sd.in_len == 6) {
			sd.in_len = 0;
			sd_command();
		}
	}
	return out;
}

/* It was put in, or gets its power back. */
static inline void sd_power_up(void)
{
	sd.on = sd.ready = false;
	sd.clocks = sd.in_len = sd.out_len = sd.out_at = 0;
}

/* ----------------------------------- FAT ---------------------------------- */

static struct {
	uint32_t start; /* of the file system; 0: without a partition table */
	uint32_t in_cluster, fat_size, root_sectors, reserved, clusters;
	bool wide;      /* FAT32 */
	bool scattered; /* no two clusters of a file follow each other */
	uint32_t used;
} fat;

static inline uint32_t sd_cluster_at(uint32_t n)
{
	return fat.start + fat.reserved + 2 * fat.fat_size + fat.root_sectors + (n - 2) * fat.in_cluster;
}

static inline uint8_t *sd_cluster(uint32_t n)
{
	return sd.data[sd_cluster_at(n)];
}

static inline void put_le(uint8_t *p, uint32_t v, unsigned bytes)
{
	while (bytes--) {
		*p++ = (uint8_t)v;
		v >>= 8;
	}
}

static inline void sd_link(uint32_t from, uint32_t to)
{
	const unsigned bytes = fat.wide ? 4 : 2;

	for (unsigned copy = 0; copy < 2; copy++) {
		put_le((uint8_t *)sd.data[fat.start + fat.reserved + copy * fat.fat_size] + from * bytes, to, bytes);
	}
}

/* The first of so many, linked with each other. */
static inline uint32_t sd_take(uint32_t clusters)
{
	const uint32_t first = fat.used;

	for (uint32_t i = 0; i < clusters; i++) {
		const uint32_t next = fat.used + 1 + (fat.scattered ? 1 + rnd(5) : 0);

		sd_link(fat.used, i + 1 < clusters ? next : 0x0FFFFFFF);
		fat.used = next;
	}
	return first;
}

/* A new card. `size` in sectors; `start` as above. */
static inline void sd_format(uint32_t size, uint32_t start, bool wide, uint32_t in_cluster)
{
	uint8_t *p;

	free(sd.data);
	sd.data = calloc(size, 512);
	if (!sd.data) {
		fail("no memory for a card");
	}
	sd.size = size;
	sd.there = true;
	fat.start = start;
	fat.wide = wide;
	fat.in_cluster = in_cluster;
	fat.root_sectors = wide ? 0 : 32;
	fat.reserved = wide ? 32 : 1;
	fat.fat_size = (size - start) / in_cluster / (wide ? 128 : 256) + 1;
	fat.clusters = (size - sd_cluster_at(2)) / in_cluster;
	fat.scattered = false;
	if (start) {
		p = sd.data[0];
		p[446 + 4] = 0x0C;
		put_le(p + 446 + 8, start, 4);
		put_le(p + 446 + 12, size - start, 4);
		put_le(p + 510, 0xAA55, 2);
	}
	p = sd.data[start];
	memcpy(p, "\xEB\x58\x90MSDOS5.0", 11);
	put_le(p + 11, 512, 2);
	p[13] = (uint8_t)in_cluster;
	put_le(p + 14, fat.reserved, 2);
	p[16] = 2;
	put_le(p + 17, fat.root_sectors * 16, 2);
	p[21] = 0xF8;
	put_le(p + 22, wide ? 0 : fat.fat_size, 2);
	put_le(p + 28, start, 4);
	put_le(p + 32, size - start, 4);
	if (wide) {
		put_le(p + 36, fat.fat_size, 4);
		put_le(p + 44, 2, 4);
		put_le(p + 48, 1, 2);
		p[66] = 0x29;
		memcpy(p + 71, "GRIDNET    FAT32   ", 19);
	} else {
		p[38] = 0x29;
		memcpy(p + 43, "GRIDNET    FAT16   ", 19);
	}
	put_le(p + 510, 0xAA55, 2);
	fat.used = 2;
	sd_link(0, 0x0FFFFFF8);
	sd_link(1, 0x0FFFFFFF);
	if (wide) {
		sd_take(1); /* the first directory */
	}
}

/* `name` with 11 characters. `directory`: its cluster, or 0 for the first directory, which
 * has to have room in its first cluster. */
static inline void sd_entry(uint32_t directory, const char *name, uint8_t kind, uint32_t cluster, uint32_t size)
{
	uint8_t *entry = directory || fat.wide ? sd_cluster(directory ? directory : 2) : sd.data[sd_cluster_at(2) - fat.root_sectors];

	while (*entry) {
		entry += 32;
	}
	memcpy(entry, name, 11);
	entry[11] = kind;
	put_le(entry + 20, cluster >> 16, 2);
	put_le(entry + 26, cluster, 2);
	put_le(entry + 28, size, 4);
}

static inline uint32_t sd_directory(const char *name)
{
	const uint32_t cluster = sd_take(1);

	sd_entry(0, name, 0x10, cluster, 0);
	sd_entry(cluster, ".          ", 0x10, cluster, 0);
	sd_entry(cluster, "..         ", 0x10, 0, 0);
	return cluster;
}

/* Returns its first cluster. */
static inline uint32_t sd_put(uint32_t directory, const char *name, const void *data, uint32_t size)
{
	const uint32_t each = fat.in_cluster * 512, first = size ? sd_take((size + each - 1) / each) : 0;
	const uint8_t *from = data;
	uint32_t cluster = first;

	sd_entry(directory, name, 0x20, first, size);
	for (uint32_t done = 0; done < size; done += each) {
		const uint32_t len = size - done < each ? size - done : each;
		const uint8_t *link = (const uint8_t *)sd.data[fat.start + fat.reserved];

		memcpy(sd_cluster(cluster), from + done, len);
		cluster = fat.wide ? (uint32_t)link[cluster * 4] | (uint32_t)link[cluster * 4 + 1] << 8 | (uint32_t)link[cluster * 4 + 2] << 16
				   : (uint32_t)link[cluster * 2] | (uint32_t)link[cluster * 2 + 1] << 8;
	}
	return first;
}

#endif
