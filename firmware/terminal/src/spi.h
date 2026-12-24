/* SPDX-License-Identifier: GPL-3.0-only */
/* The two SPI buses. SPI0, with the memory chips and the card, is also a device for Zephyr's
 * drivers; its own driver takes three times as long, and at a speed that is too low for it
 * goes on, without a word, with that of the chip before. */
#ifndef SPI_H
#define SPI_H

#include <gd32vf103.h>
#include <stdbool.h>
#include <stddef.h>

/* The fastest that is not faster than `hz`. `spi` is SPI0 or SPI1, which run from 54 MHz. */
void spi_speed(uint32_t spi, uint32_t hz, bool mode3);
/* Either may be NULL. */
void spi_bytes(uint32_t spi, const uint8_t *out, uint8_t *in, size_t len);

#endif
