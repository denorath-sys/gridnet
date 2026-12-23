/* SPDX-License-Identifier: GPL-3.0-only */
/* SipHash-2-4: a short hash nobody can find collisions for without the key
 * (Aumasson and Bernstein, 2012). For recognising packets, not for signing. */
#ifndef GRIDNET_SIPHASH_H
#define GRIDNET_SIPHASH_H

#include <stddef.h>
#include <stdint.h>

#define GN_SIPHASH_KEY_SIZE 16

struct gn_siphash {
	uint64_t v[4];
	uint64_t word;
	uint32_t len;
};

void gn_siphash_init(struct gn_siphash *h, const uint8_t key[GN_SIPHASH_KEY_SIZE]);
void gn_siphash_add(struct gn_siphash *h, const uint8_t *data, size_t len);
uint64_t gn_siphash_end(struct gn_siphash *h);

#endif
