/* SPDX-License-Identifier: GPL-3.0-only */
/* What is on the first SPI bus of the Main Board, byte by byte as on the wire: a W25Q64 flash
 * chip, a 23LC1024 memory chip and an SD card. The program stops if they are used in a way
 * that their data sheets forbid. Times are in cycles of the processor. */
#ifndef PARTS_H
#define PARTS_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define MS 108000ull /* cycles */

static uint32_t rnd(uint32_t below);
static void fail(const char *why, ...) __attribute__((noreturn, format(printf, 1, 2)));
static uint64_t cycles;

/* --------------------------------- W25Q64 --------------------------------- */

#define FLASH_SIZE 0x800000u

static struct {
	uint8_t data[FLASH_SIZE], before[4096], page[256];
	uint32_t at, changing, changing_size;
	uint64_t busy_until;
	unsigned n; /* bytes since it was selected */
	uint8_t command;
	bool may_write;
	bool dead; /* no contact */
	unsigned long programs, erases, bytes_read, reads;
} flash;

static uint8_t flash_byte(uint8_t in)
{
	const unsigned n = flash.n++;
	const bool busy = cycles < flash.busy_until;

	if (flash.dead) {
		return 0xFF;
	}
	if (!n) {
		flash.command = in;
		flash.at = 0;
		if (busy && in != 0x05) {
			fail("flash: command %02x while it is busy", in);
		}
		return 0xFF;
	}
	switch (flash.command) {
	case 0x9F:
		return n <= 3 ? (const uint8_t[]){0xEF, 0x40, 0x17}[n - 1] : 0;
	case 0x05:
		return (uint8_t)(busy | (flash.may_write && !busy ? 2 : 0) | (flash.may_write && busy ? 2 : 0));
	case 0x03:
	case 0x02:
	case 0x20:
		if (n <= 3) {
			flash.at = flash.at << 8 | in;
			if (flash.at >= FLASH_SIZE) {
				fail("flash: address %x", flash.at);
			}
			return 0xFF;
		}
		if (flash.command == 0x03) {
			flash.bytes_read++;
			return flash.data[(flash.at + n - 4) % FLASH_SIZE];
		}
		if (flash.command == 0x02) {
			if (n - 4 >= 256 || (flash.at & 0xFF) + n - 4 >= 256) {
				fail("flash: a page is programmed over its end");
			}
			flash.page[n - 4] = in;
			return 0xFF;
		}
		fail("flash: too long");
	case 0xAB:
	case 0x06:
	case 0x04:
	default:
		fail("flash: command %02x with %u bytes", flash.command, n);
	}
}

static void flash_change(uint32_t at, uint32_t size, uint64_t takes)
{
	flash.changing = at;
	flash.changing_size = size;
	memcpy(flash.before, flash.data + at, size);
	flash.busy_until = cycles + takes;
}

static void flash_released(void)
{
	const unsigned n = flash.n;

	flash.n = 0;
	if (!n || flash.dead) {
		return;
	}
	if (flash.busy_until <= cycles && flash.changing_size && flash.command != 0x05) {
		flash.changing_size = 0;
	}
	flash.reads += flash.command == 0x03;
	switch (flash.command) {
	case 0x06:
		flash.may_write = true;
		break;
	case 0x04:
		flash.may_write = false;
		break;
	case 0x02:
		if (!flash.may_write || n <= 4) {
			fail("flash: programs without having asked");
		}
		flash_change(flash.at, n - 4, MS * 2 / 5 + rnd(MS));
		for (unsigned i = 0; i < n - 4; i++) {
			if (flash.page[i] & ~flash.data[flash.at + i]) {
				fail("flash: %x is programmed without having been erased", flash.at + i);
			}
			flash.data[flash.at + i] &= flash.page[i];
		}
		flash.may_write = false;
		flash.programs++;
		break;
	case 0x20:
		if (!flash.may_write || n != 4) {
			fail("flash: erases without having asked");
		}
		flash_change(flash.at & ~4095u, 4096, 45 * MS + rnd(80 * MS));
		memset(flash.data + (flash.at & ~4095u), 0xFF, 4096);
		flash.may_write = false;
		flash.erases++;
		break;
	default:
		break;
	}
}

/* What it was doing is half done, in no order. */
static void flash_loses_power(void)
{
	if (cycles < flash.busy_until) {
		for (uint32_t i = 0; i < flash.changing_size; i++) {
			const uint8_t mask = (uint8_t)rnd(256);

			flash.data[flash.changing + i] =
				(uint8_t)((flash.data[flash.changing + i] & mask) | (flash.before[i] & ~mask));
		}
	}
	flash.busy_until = 0;
	flash.changing_size = 0;
	flash.may_write = false;
	flash.n = 0;
}

/* -------------------------------- 23LC1024 -------------------------------- */

static struct {
	uint8_t data[1 << 17];
	uint32_t at;
	unsigned n;
	uint8_t command;
	unsigned long bytes;
} sram;

static uint8_t sram_byte(uint8_t in)
{
	const unsigned n = sram.n++;

	if (!n) {
		if (in != 2 && in != 3) {
			fail("memory: command %02x", in);
		}
		sram.command = in;
		sram.at = 0;
		return 0xFF;
	}
	if (n <= 3) {
		sram.at = sram.at << 8 | in;
		return 0xFF;
	}
	sram.bytes++;
	if (sram.command == 3) {
		return sram.data[(sram.at + n - 4) % sizeof(sram.data)];
	}
	sram.data[(sram.at + n - 4) % sizeof(sram.data)] = in;
	return 0xFF;
}

/* --------------------------------- SD card -------------------------------- */

#define SD_SECTORS 80000u
#define SD_START 2048u /* the partition */

static struct {
	uint8_t data[SD_SECTORS][512];
	uint8_t in[6], out[1100];
	unsigned in_len, out_len, out_at;
	unsigned wakes; /* questions until it has started */
	bool there, on, app, ready, many;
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
	if (sd.next >= SD_SECTORS) {
		fail("card: sector %u", sd.next);
	}
	sd_block(sd.data[sd.next++], 512);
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
		sd.ready = false;
		sd.wakes = 3;
		sd.out[1] = 1;
		break;
	case 8:
		sd_out((const uint8_t[]){0, 0, 1, sd.in[4]}, 4);
		break;
	case 9:
		{
			uint8_t csd[16] = {0x40, 0x0E, 0, 0x32, 0x5B, 0x59, 0, 0, 0, 0, 0x7F, 0x80, 0x0A, 0x40, 0, 0};
			const uint32_t size = SD_SECTORS / 1024 - 1;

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
	case 59:
		break;
	case 17:
	case 18:
		sd.next = argument;
		sd_sector();
		sd.many = command == 18;
		break;
	case 55:
	case 0x137:
		sd.app = true;
		break;
	case 58:
		sd_out(sd.ready ? (const uint8_t[]){0xC0, 0xFF, 0x80, 0} : (const uint8_t[]){0, 0xFF, 0x80, 0}, 4);
		break;
	case 0x129:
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

/* FAT32 in a partition, as cards are sold: a sector for each cluster, and the
 * directory /APPS with the files that are put there. */
#define SD_RESERVED 32u
#define SD_FAT 600u

static uint8_t *sd_cluster(uint32_t n)
{
	return sd.data[SD_START + SD_RESERVED + 2 * SD_FAT + n - 2];
}

static uint32_t sd_used;

static void put_le(uint8_t *p, uint32_t v, unsigned bytes)
{
	while (bytes--) {
		*p++ = (uint8_t)v;
		v >>= 8;
	}
}

static uint32_t sd_take(uint32_t clusters)
{
	const uint32_t first = sd_used;

	for (uint32_t i = 0; i < clusters; i++, sd_used++) {
		for (unsigned copy = 0; copy < 2; copy++) {
			put_le(sd.data[SD_START + SD_RESERVED + copy * SD_FAT + sd_used / 128] + sd_used % 128 * 4,
			       i + 1 < clusters ? sd_used + 1 : 0x0FFFFFFF, 4);
		}
	}
	return first;
}

static void sd_entry(uint8_t *dir, const char *name, uint8_t kind, uint32_t cluster, uint32_t size)
{
	while (*dir) {
		dir += 32;
	}
	memset(dir, ' ', 11);
	memcpy(dir, name, strlen(name));
	dir[11] = kind;
	put_le(dir + 20, cluster >> 16, 2);
	put_le(dir + 26, cluster, 2);
	put_le(dir + 28, size, 4);
}

static uint32_t sd_apps;

static void sd_format(void)
{
	uint8_t *p = sd.data[0];

	memset(sd.data, 0, sizeof(sd.data));
	p[446 + 4] = 0x0C;
	put_le(p + 446 + 8, SD_START, 4);
	put_le(p + 446 + 12, SD_SECTORS - SD_START, 4);
	p[510] = 0x55;
	p[511] = 0xAA;
	p = sd.data[SD_START];
	memcpy(p, "\xEB\x58\x90MSDOS5.0", 11);
	put_le(p + 11, 512, 2);
	p[13] = 1;
	put_le(p + 14, SD_RESERVED, 2);
	p[16] = 2;
	p[21] = 0xF8;
	put_le(p + 28, SD_START, 4);
	put_le(p + 32, SD_SECTORS - SD_START, 4);
	put_le(p + 36, SD_FAT, 4);
	put_le(p + 44, 2, 4);
	put_le(p + 48, 1, 2);
	p[66] = 0x29;
	memcpy(p + 71, "GRIDNET    FAT32   ", 19);
	p[510] = 0x55;
	p[511] = 0xAA;
	sd_used = 0;
	sd_take(1);
	sd_take(1);
	sd_take(1); /* the first directory */
	sd_apps = sd_take(1);
	sd_entry(sd_cluster(2), "APPS", 0x10, sd_apps, 0);
	sd_entry(sd_cluster(sd_apps), ".", 0x10, sd_apps, 0);
	sd_entry(sd_cluster(sd_apps), "..", 0x10, 0, 0);
	sd.there = true;
}

static void sd_put(const char *name, const char *text)
{
	const uint32_t size = (uint32_t)strlen(text), first = sd_take((size + 511) / 512);

	memcpy(sd_cluster(first), text, size);
	sd_entry(sd_cluster(sd_apps), name, 0x20, first, size);
}

#endif
