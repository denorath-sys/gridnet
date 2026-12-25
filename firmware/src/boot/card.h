/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Reading an SD card over SPI, for the bootloader, which looks for GRIDNET.BIN in its first
 * directory, and for copying applications (../files/card_apps.h). FAT16 or FAT32, with or
 * without a partition table. Only short names: 8 characters and 3. Plain C99, no allocation.
 * Nothing on the card is trusted: whatever it says, only its own buffers are written.
 */
#ifndef GRIDNET_CARD_H
#define GRIDNET_CARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GN_SECTOR 512

struct gn_card_host {
	void *ctx;
	/* 400 kHz at most, or if `fast`, 25 MHz. SPI mode 0. */
	void (*speed)(void *ctx, bool fast);
	void (*select)(void *ctx, bool on);
	uint8_t (*exchange)(void *ctx, uint8_t out);
	void (*wait_ms)(void *ctx);
};

/* All private to card.c, but `first`. */
struct gn_card {
	const struct gn_card_host *host;
	bool by_sector; /* how it counts; otherwise in bytes */
	bool wide;      /* FAT32 */
	uint32_t fat, data, clusters, root, root_sectors;
	uint32_t in_cluster;
	uint32_t first, at, index; /* of the file: its first cluster, and which one is number `index` */
	uint32_t table_at;         /* the sector in `table` */
	uint8_t table[GN_SECTOR];
};

enum gn_card_result { GN_CARD_ERROR, GN_CARD_END, GN_CARD_FOUND };
/* Bits of an entry's byte 11. A part of a long name has the first of them, too. */
enum { GN_CARD_LABEL = 0x08, GN_CARD_DIRECTORY = 0x10 };

/* False if there is no card, or it cannot be read. `host` has to stay. */
bool gn_card_begin(struct gn_card *c, const struct gn_card_host *host);
/* Shows `each` the entries of a directory, 32 bytes each, deleted ones as well, until it returns
 * true: GN_CARD_FOUND. `directory` is its first cluster, or 0 for the first one. */
enum gn_card_result gn_card_walk(struct gn_card *c, uint32_t directory, bool (*each)(void *to, const uint8_t *entry),
				 void *to);
#define GN_CARD_NAME 11 /* characters, as in "GRIDNET BIN" */
/* What gn_card_read() reads from now on; of a directory, `first` says where it is. `kind`: 0 or
 * GN_CARD_DIRECTORY. */
enum gn_card_result gn_card_find(struct gn_card *c, uint32_t directory, const char *name, uint8_t kind, uint32_t *size);
/* GRIDNET.BIN. False if there is no card, no such file, or it cannot be read. */
bool gn_card_open(struct gn_card *c, const struct gn_card_host *host, uint32_t *size);
/* Sector `n` of the file, from 0. */
bool gn_card_read(struct gn_card *c, uint32_t n, uint8_t data[GN_SECTOR]);

#endif
