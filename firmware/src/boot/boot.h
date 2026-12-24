/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * What the bootloader of the Terminal's main processor decides: which firmware runs, and
 * whether that on the SD card is installed first. Plain C99; the pins and the flash are in
 * firmware/bootloader/main.c. See "Firmware Update" in docs/firmware-arch.md.
 *
 * The file on the card is, byte for byte, what is in flash behind the bootloader:
 *
 *       0  signature, Ed25519, of everything after it
 *      64  "GNT1"
 *      68  size of all this
 *      72  version: major << 16 | minor << 8 | the rest. Only a higher one is installed
 *      76  where it starts
 *      80  0
 *     124  CRC-32 of everything after the signature but these 4 bytes
 *     128  the program
 *
 * Numbers are little-endian. There is only room for one firmware, so it is written over the
 * old one, its first page last. Until that is there, it does not count, and the bootloader
 * starts over from the card.
 */
#ifndef GRIDNET_BOOT_H
#define GRIDNET_BOOT_H

#include "card.h"

#define GN_BOOT_HEAD 128
#define GN_BOOT_PAGE 1024

struct gn_boot_host {
	void *ctx;
	struct gn_card_host card;
	const uint8_t *key; /* 32 bytes: whose firmware it takes */
	/* The flash behind the bootloader, `room` bytes, whole pages. */
	const uint8_t *flash;
	uint32_t room;
	uint32_t address; /* that `flash` has for the processor */
	void (*erase)(void *ctx, uint32_t at);
	/* An erased page. Whether that worked is seen by reading it. */
	void (*program)(void *ctx, uint32_t at, const uint8_t data[GN_BOOT_PAGE]);
	/* In row 0 to 2 of the display, instead of what is there. 48 characters at most. */
	void (*say)(void *ctx, unsigned row, const char *text);
};

/* Returns where the firmware starts, as soon as there is one. */
uint32_t gn_boot(const struct gn_boot_host *host);

#endif
