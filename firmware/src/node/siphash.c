/* SPDX-License-Identifier: GPL-3.0-only */
#include "siphash.h"

static uint64_t rotl(uint64_t x, int by)
{
	return x << by | x >> (64 - by);
}

static void rounds(uint64_t v[4], int n)
{
	while (n--) {
		v[0] += v[1];
		v[1] = rotl(v[1], 13) ^ v[0];
		v[0] = rotl(v[0], 32);
		v[2] += v[3];
		v[3] = rotl(v[3], 16) ^ v[2];
		v[0] += v[3];
		v[3] = rotl(v[3], 21) ^ v[0];
		v[2] += v[1];
		v[1] = rotl(v[1], 17) ^ v[2];
		v[2] = rotl(v[2], 32);
	}
}

static void absorb(struct gn_siphash *h, uint64_t word)
{
	h->v[3] ^= word;
	rounds(h->v, 2);
	h->v[0] ^= word;
}

void gn_siphash_init(struct gn_siphash *h, const uint8_t key[GN_SIPHASH_KEY_SIZE])
{
	uint64_t k[2] = {0, 0};

	for (int i = 0; i < GN_SIPHASH_KEY_SIZE; i++) {
		k[i / 8] |= (uint64_t)key[i] << (8 * (i % 8));
	}
	h->v[0] = k[0] ^ UINT64_C(0x736f6d6570736575);
	h->v[1] = k[1] ^ UINT64_C(0x646f72616e646f6d);
	h->v[2] = k[0] ^ UINT64_C(0x6c7967656e657261);
	h->v[3] = k[1] ^ UINT64_C(0x7465646279746573);
	h->word = 0;
	h->len = 0;
}

void gn_siphash_add(struct gn_siphash *h, const uint8_t *data, size_t len)
{
	while (len--) {
		h->word |= (uint64_t)*data++ << (8 * (h->len % 8));
		if (++h->len % 8 == 0) {
			absorb(h, h->word);
			h->word = 0;
		}
	}
}

uint64_t gn_siphash_end(struct gn_siphash *h)
{
	absorb(h, h->word | (uint64_t)h->len << 56);
	h->v[2] ^= 0xFF;
	rounds(h->v, 4);
	return h->v[0] ^ h->v[1] ^ h->v[2] ^ h->v[3];
}
