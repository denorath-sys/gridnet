/* SPDX-License-Identifier: GPL-3.0-only */
/* An Adapter and a Terminal that get each other's frames, and others, damaged
 * and in any order, under the sanitizers. Every buffer they are given is exactly
 * as large as it says. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pairing.h"

static uint32_t state = 1;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

static struct gn_adapter adapter;
static struct gn_terminal terminal;
static struct {
	uint8_t data[GN_PAIRING_FRAME_MAX + 8];
	size_t len;
} last[8];
static uint32_t sum, paired, wrong;
static bool may_choose;

static void on_send(void *ctx, const uint8_t *frame, size_t len)
{
	const size_t place = rnd(6) ? frame[4] - 1u : rnd(8);

	(void)ctx;
	assert(len >= 5 && len <= GN_PAIRING_FRAME_MAX);
	memcpy(last[place].data, frame, len);
	last[place].len = len;
	for (size_t i = 0; i < len; i++) {
		sum = sum * 31 + frame[i];
	}
}

static void on_random(void *ctx, uint8_t *out, size_t len)
{
	(void)ctx;
	while (len--) {
		*out++ = (uint8_t)rnd(256);
	}
}

static bool on_keep(void *ctx, const struct gn_pairing_link *own, struct gn_addr whom, const uint8_t *key)
{
	(void)ctx;
	assert(memcmp(whom.b, terminal.address.b, 4) == 0 && memcmp(key, terminal.key, GN_KEY_SIZE) == 0);
	assert(memcmp(own->key, adapter.own.key, GN_KEY_SIZE) == 0);
	return rnd(4) != 0;
}

static void on_found(void *ctx, const uint8_t *id, bool owned)
{
	(void)ctx;
	if (may_choose) { /* right here is allowed */
		gn_terminal_choose(&terminal, id, owned, 0, terminal.send_at);
	}
}

static void on_result(void *ctx, enum gn_pairing_result result, const struct gn_pairing_link *link)
{
	(void)ctx;
	assert((link != NULL) == (result == GN_PAIRED));
	if (link) {
		assert(memcmp(link->key, adapter.own.key, GN_KEY_SIZE) == 0);
		paired++;
	}
	if (result == GN_WRONG_CODE) {
		wrong++;
		if (rnd(2)) {
			gn_terminal_choose(&terminal, adapter.id, false, 0, 0);
		}
	}
}

int main(void)
{
	const struct gn_adapter_callbacks for_adapter = {NULL, on_send, on_random, on_keep};
	const struct gn_terminal_callbacks for_terminal = {NULL, on_send, on_random, on_found, on_result};
	const struct gn_addr address = {{1, 2, 3, 4}};
	uint8_t key[GN_KEY_SIZE];

	on_random(NULL, key, sizeof(key));
	gn_terminal_init(&terminal, address, key, &for_terminal);
	for (int round = 0; round < 60; round++) {
		int64_t now = rnd(2) ? rnd(1000000) : (int64_t)1 << 33;

		key[0] = (uint8_t)round;
		gn_adapter_init(&adapter, key, NULL, &for_adapter, now);
		gn_terminal_stop(&terminal);
		for (int step = 0; step < 400; step++) {
			const bool to_adapter = rnd(2);
			const uint8_t wanted = to_adapter ? adapter.s.waits_for : terminal.s.waits_for;
			const size_t from = wanted && rnd(3) ? wanted - 1u : rnd(8);
			const size_t len = rnd(20) ? last[from].len : rnd((uint32_t)sizeof(last[0].data));
			uint8_t *frame = malloc(len ? len : 1);

			assert(frame);
			memcpy(frame, last[from].data, len);
			if (len && rnd(8) == 0) {
				frame[rnd((uint32_t)len)] = (uint8_t)rnd(256);
			}
			may_choose = rnd(2);
			if (to_adapter) {
				gn_adapter_receive(&adapter, frame, len, now);
			} else {
				gn_terminal_receive(&terminal, frame, len, now);
			}
			free(frame);
			if (rnd(100) == 0) {
				gn_terminal_seek(&terminal, now);
			} else if (terminal.s.waits_for ? rnd(100) == 0 : rnd(4) == 0) {
				gn_terminal_choose(&terminal, adapter.id, rnd(2), (uint8_t)rnd(4), now);
			}
			if (rnd(3) == 0) {
				char code[GN_PAIRING_CODE_LENGTH + 2] = {0};

				for (size_t i = 0; i < GN_PAIRING_CODE_LENGTH; i++) {
					code[i] = (char)('0' + adapter.code[i]);
				}
				code[rnd(sizeof(code) - 1)] ^= rnd(4) == 0;
				gn_terminal_enter(&terminal, code, now);
			}
			gn_terminal_run(&terminal, now);
			assert(gn_terminal_next(&terminal) > now);
			assert(adapter.tries <= 5);
			(void)gn_adapter_light(&adapter, now);
			now += rnd(100) ? rnd(300) : rnd(90000);
		}
	}
	assert(paired > 20 && wrong > 20);
	printf("stress_pairing: ok %08x\n", (unsigned)sum);
	return 0;
}
