/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Reading an SD card over SPI, and the file GRIDNET.BIN in its first directory, for the
 * bootloader. FAT16 or FAT32, with or without a partition table. Plain C99, no allocation.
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

/* All private to card.c. */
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

/* False if there is no card, no such file, or it cannot be read. */
bool gn_card_open(struct gn_card *c, const struct gn_card_host *host, uint32_t *size);
/* Sector `n` of the file, from 0. */
bool gn_card_read(struct gn_card *c, uint32_t n, uint8_t data[GN_SECTOR]);

#endif
