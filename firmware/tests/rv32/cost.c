/* SPDX-License-Identifier: GPL-3.0-only */
/* What the cryptography and the Forth VM cost on a 32-bit RISC-V: instructions, which QEMU
 * counts exactly, and stack. Time on the chip is more than one cycle for each,
 * and depends on the flash cache; only the hardware can tell. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "auth.h"
#include "forth.h"
#include "monocypher.h"
#include "node.h"
#include "pairing.h"

#define PAINT 0xA5
#define PAINTED 0x8000

static void store_peer(void *ctx, uint8_t slot, const struct gn_peer_record *rec)
{
	(void)ctx, (void)slot, (void)rec;
}

static void store_delivered(void *ctx, uint8_t slot, uint32_t seq)
{
	(void)ctx, (void)slot, (void)seq;
}

static void store_week(void *ctx, uint8_t hours)
{
	(void)ctx, (void)hours;
}

static void conflict(void *ctx, struct gn_addr addr, const uint8_t *known, const uint8_t *offered)
{
	(void)ctx, (void)addr, (void)known, (void)offered;
}

static const struct gn_auth_callbacks cb = {0, store_peer, store_delivered, store_week, conflict};
static const uint8_t seed_a[32] = {1}, seed_b[32] = {2};
static const struct gn_addr addr_a = {{1, 1, 1, 1}}, addr_b = {{1, 1, 1, 2}};
static struct gn_auth *a, *b;
static struct gn_packet pkt;
static uint8_t payload[GN_PAYLOAD_MAX], signature[GN_SIGNATURE_SIZE];
static int result;

static void do_nothing(void) {}
static void do_init(void) { gn_auth_init(a, addr_a, seed_a, &cb); }
static void do_sign(void) { gn_auth_sign(a, &pkt, signature); }
static void do_seal(void) { result = gn_auth_seal(a, &pkt, false, payload); }
static void do_judge(void) { result = gn_auth_judge(b, &pkt); }

/* What an Adapter does when somebody has typed the code. */
static void do_pair(void)
{
	static const uint8_t code[4] = {1, 2, 3, 4}, nonces[32], secret[32] = {5}, theirs[32] = {9};
	uint8_t g[32], ours[32], isk[64];

	gn_cpace_generator(g, code, 4, nonces, 26, nonces, 32);
	crypto_x25519(ours, secret, g);
	result = gn_cpace_key(isk, nonces, 32, secret, theirs, theirs, ours, nonces, 0, nonces, 0);
}

/* The Forth VM: how much for each word, and how often it needs the memory chip. */
static struct gn_forth forth;
static uint8_t chip[128 * 1024];
static const char *program;
static unsigned transfers, words;

static bool chip_read(void *ctx, uint32_t addr, uint8_t *data)
{
	(void)ctx;
	transfers++;
	memcpy(data, chip + addr, GN_FORTH_LINE);
	return true;
}

static bool chip_write(void *ctx, uint32_t addr, const uint8_t *data)
{
	(void)ctx;
	transfers++;
	memcpy(chip + addr, data, GN_FORTH_LINE);
	return true;
}

static int source(void *ctx)
{
	(void)ctx;
	return *program ? (uint8_t)*program++ : -1;
}

static void print(void *ctx, const uint8_t *text, size_t len)
{
	(void)ctx, (void)text, (void)len;
}

static unsigned at_a_time;

static void do_forth(void)
{
	transfers = words = 0;
	while (gn_forth_run(&forth, 0, at_a_time) == GN_FORTH_BUSY) {
		words += at_a_time;
	}
	result = (int)forth.error;
}

static unsigned instructions(void)
{
	unsigned n;

	__asm__ volatile("csrr %0, minstret" : "=r"(n));
	return n;
}

static void __attribute__((noinline)) measure(const char *what, void (*f)(void), int expected)
{
	unsigned char *sp = __builtin_frame_address(0), *p = sp - PAINTED;
	unsigned count;

	for (unsigned char *q = p; q < sp - 256; q++) {
		*(volatile unsigned char *)q = PAINT;
	}
	result = expected;
	count = instructions();
	f();
	count = instructions() - count;
	while (*(volatile unsigned char *)p == PAINT) {
		p++;
	}
	printf("%s: %u instructions, %u bytes of stack%s\n", what, count, (unsigned)(sp - p),
	       result == expected ? "" : " FAILED");
}

static void pin(struct gn_auth *at, const struct gn_auth *whose, struct gn_addr addr)
{
	struct gn_peer_record rec;

	memset(&rec, 0, sizeof(rec));
	rec.addr = addr;
	memcpy(rec.key, gn_auth_public_key(whose), GN_KEY_SIZE);
	gn_auth_load_peer(at, 0, &rec);
}

int main(void)
{
	a = malloc(sizeof(*a));
	b = malloc(sizeof(*b));
	printf("sizeof(struct gn_auth) = %u, struct gn_node = %u, struct gn_router = %u\n", (unsigned)sizeof(*a),
	       (unsigned)sizeof(struct gn_node), (unsigned)sizeof(struct gn_router));
	measure("nothing", do_nothing, 0);
	measure("start, with the public key", do_init, 0);
	gn_auth_init(b, addr_b, seed_b, &cb);
	pin(a, b, addr_b);
	pin(b, a, addr_a);

	pkt.src = addr_a;
	pkt.dst = (struct gn_addr){{0xFF, 0xFF, 0xFF, 0xFF}};
	pkt.seq = 1;
	pkt.type = GN_ROUTE;
	pkt.payload = payload;
	pkt.payload_len = 100;
	measure("sign 100 bytes", do_sign, 0);
	pkt.signature = signature;
	measure("verify them", do_judge, GN_TRUST_PINNED);

	pkt.signature = 0;
	pkt.type = GN_MSG;
	pkt.dst = addr_b;
	measure("seal 100 bytes, first for this peer", do_seal, 1);
	pkt.payload_len = 100;
	measure("seal 100 bytes, key known", do_seal, 1);
	memset(payload, 0, sizeof(payload));
	do_seal();
	pkt.payload_len = 100 + GN_TAG_SIZE;
	measure("open them, first from this peer", do_judge, GN_TRUST_PINNED);
	measure("open them, key known", do_judge, GN_TRUST_PINNED);
	measure("pair", do_pair, 1);

	{
		static const char *const programs[][2] = {
			{"count to 10000", ": X 10000 0 DO LOOP ; X"},
			{"20th Fibonacci number, recursively", ": FIB DUP 2 < IF DROP 1 ELSE DUP 1 - FIB SWAP 2 - FIB + THEN ; 20 FIB ."},
			{"primes below 5000, with an array",
			 "VARIABLE A 4999 ALLOT VARIABLE N : MARK DUP DUP + BEGIN DUP 5000 < WHILE 1 OVER A + ! OVER + REPEAT DROP DROP ; "
			 ": X 5000 2 DO A I + @ 0 = IF N @ 1 + N ! I MARK THEN LOOP N @ . ; X"},
		};
		static const struct gn_forth_host host = {0, chip_read, chip_write, source, print, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, false};

		for (unsigned i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
			gn_forth_init(&forth, &host, sizeof(chip));
			program = programs[i][1];
			at_a_time = 1; /* to count them */
			do_forth();
			gn_forth_init(&forth, &host, sizeof(chip));
			program = programs[i][1];
			at_a_time = 1000;
			measure(programs[i][0], do_forth, 0);
			words = words / 1000 * 1000;
			printf("    about %u words, %u transfers of 32 bytes\n", words, transfers);
		}
	}
	return 0;
}
