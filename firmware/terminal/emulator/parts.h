/* SPDX-License-Identifier: GPL-3.0-only */
/* What is on the first SPI bus of the Main Board, byte by byte as on the wire: a W25Q64 flash
 * chip and a 23LC1024 memory chip; the SD card is in ../../tests/sdcard.h. The program stops if they are used in a way
 * that their data sheets forbid. Times are in cycles of the processor. */
#ifndef PARTS_H
#define PARTS_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "sdcard.h"

#define MS 108000ull /* cycles */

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

#endif
