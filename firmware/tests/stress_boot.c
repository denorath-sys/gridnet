/* SPDX-License-Identifier: GPL-3.0-only */
/* The bootloader's decisions on cards of all kinds: genuine firmware, newer and older, made by
 * somebody else, damaged, exchanged while it is being installed; cards that are full of
 * nonsense; a flash that fails; and a loss of power at any moment. */
#undef NDEBUG
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>

#include "boot.h"
#include "monocypher-ed25519.h"
#include "sdcard.h"

#define ROOM (24 * GN_BOOT_PAGE)
#define ADDRESS 0x08005000u

static uint32_t state = 1;

static uint32_t rnd(uint32_t n)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % n;
}

static void fail(const char *why, ...)
{
	va_list args;

	va_start(args, why);
	vprintf(why, args);
	va_end(args);
	puts("");
	abort();
}

/* ---------------------------------- firmware ------------------------------ */

struct image {
	uint8_t bytes[ROOM + 5000];
	uint32_t size, version, start;
};

static uint8_t secret[64], ours[32], strange_secret[64], strange[32];

static uint32_t slow_crc32(uint32_t crc, const uint8_t *p, uint32_t len)
{
	while (len--) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++) {
			crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
		}
	}
	return crc;
}

static void sign(struct image *m, const uint8_t key[64])
{
	put_le(m->bytes + 124, ~slow_crc32(slow_crc32(UINT32_MAX, m->bytes + 64, 60), m->bytes + 128, m->size - 128), 4);
	crypto_ed25519_sign(m->bytes, key, m->bytes + 64, m->size - 64);
}

static void make(struct image *m, uint32_t version, uint32_t size)
{
	memset(m, 0, sizeof(*m));
	m->size = size;
	m->version = version;
	m->start = ADDRESS + 128 + 2 * rnd((size - 128) / 2);
	memcpy(m->bytes + 64, "GNT1", 4);
	put_le(m->bytes + 68, size, 4);
	put_le(m->bytes + 72, version, 4);
	put_le(m->bytes + 76, m->start, 4);
	for (uint32_t i = 128; i < size; i++) {
		m->bytes[i] = (uint8_t)rnd(256);
	}
	sign(m, secret);
}

static uint32_t any_size(void)
{
	switch (rnd(6)) {
	case 0:
		return ROOM;
	case 1:
		return 130 + rnd(1000);
	case 2:
		return GN_BOOT_PAGE * (1 + rnd(24));
	default:
		return 130 + rnd(ROOM - 130);
	}
}

/* ----------------------------------- board -------------------------------- */

static uint8_t flash[ROOM];
static bool erased[ROOM / GN_BOOT_PAGE];
static char said[3][49];
static jmp_buf out;
enum { STARTED, NO_POWER, WAITS, BROKEN };
static unsigned changes, cut_at, bad_page, bad_times, now, patience;
static unsigned long exchanged;
static bool is_selected, is_fast, is_protected;
static void (*at_first_change)(void);
static unsigned long count_cuts, count_installed, count_refused, count_broken, count_swapped, count_waits;

static void on_speed(void *ctx, bool fast)
{
	(void)ctx;
	is_fast = fast;
}

static void on_select(void *ctx, bool on)
{
	(void)ctx;
	is_selected = on;
}

static uint8_t on_exchange(void *ctx, uint8_t byte)
{
	(void)ctx;
	assert(++exchanged < 60000000);
	if (!is_selected) {
		sd.clocks += 8;
		return 0xFF;
	}
	assert(!is_fast || sd.ready || !sd.there);
	return sd_byte(byte);
}

static void on_wait(void *ctx)
{
	(void)ctx;
	if (++now > patience) {
		longjmp(out, strstr(said[0], "worn out") ? BROKEN : WAITS);
	}
}

/* Something in flash is about to change. Returns true if the power fails during it. */
static bool changes_now(void)
{
	if (at_first_change) {
		at_first_change();
		at_first_change = NULL;
	}
	return ++changes == cut_at;
}

static void half(uint8_t *to, const uint8_t *from)
{
	for (unsigned i = 0; i < GN_BOOT_PAGE; i++) {
		const uint8_t mask = (uint8_t)(rnd(3) ? rnd(256) : rnd(2) * 255);

		to[i] = (uint8_t)((to[i] & mask) | (from[i] & ~mask));
	}
}

static void on_erase(void *ctx, uint32_t at)
{
	static uint8_t blank[GN_BOOT_PAGE];

	(void)ctx;
	assert(at < ROOM && at % GN_BOOT_PAGE == 0);
	memset(blank, 0xFF, sizeof(blank));
	if (is_protected) {
		erased[at / GN_BOOT_PAGE] = true;
		return;
	}
	if (changes_now()) {
		half(flash + at, blank);
		erased[at / GN_BOOT_PAGE] = false;
		longjmp(out, NO_POWER);
	}
	memset(flash + at, 0xFF, GN_BOOT_PAGE);
	erased[at / GN_BOOT_PAGE] = true;
}

static void on_program(void *ctx, uint32_t at, const uint8_t data[GN_BOOT_PAGE])
{
	(void)ctx;
	assert(at < ROOM && at % GN_BOOT_PAGE == 0 && erased[at / GN_BOOT_PAGE]);
	erased[at / GN_BOOT_PAGE] = false;
	if (is_protected) {
		return;
	}
	if (changes_now()) {
		half(flash + at, data);
		longjmp(out, NO_POWER);
	}
	memcpy(flash + at, data, GN_BOOT_PAGE);
	if (at / GN_BOOT_PAGE == bad_page && bad_times) {
		bad_times--;
		flash[at + rnd(GN_BOOT_PAGE)] ^= (uint8_t)(1 << rnd(8));
	}
}

static void on_say(void *ctx, unsigned row, const char *text)
{
	(void)ctx;
	assert(row < 3 && strlen(text) <= 48);
	strcpy(said[row], text);
}

static const struct gn_boot_host host = {
	.card = {NULL, on_speed, on_select, on_exchange, on_wait},
	.key = ours,
	.flash = flash,
	.room = ROOM,
	.address = ADDRESS,
	.erase = on_erase,
	.program = on_program,
	.say = on_say,
};

/* The power comes on. Returns how it ended; `start`: where the firmware starts. */
static int power_on(unsigned most_ms, uint32_t *start)
{
	static uint32_t result;
	int how;

	sd_power_up();
	memset(said, 0, sizeof(said));
	is_selected = is_fast = false;
	changes = now = 0;
	exchanged = 0;
	patience = most_ms;
	how = setjmp(out);
	if (!how) {
		result = gn_boot(&host);
	}
	*start = result;
	return how;
}

static bool has(const struct image *m)
{
	return !memcmp(flash, m->bytes, m->size);
}

static void put_in_flash(const struct image *m)
{
	memset(flash, 0xFF, sizeof(flash));
	if (m) {
		memcpy(flash, m->bytes, m->size);
	}
}

/* ----------------------------------- cards -------------------------------- */

static void new_card(void)
{
	const bool wide = rnd(3) == 0;
	const uint32_t in_cluster = 1u << rnd(wide ? 2 : 4), start = rnd(3) ? 63 + rnd(5000) : 0;
	const uint32_t clusters = wide ? 66500 + rnd(3000) : 4200 + rnd(rnd(2) ? 3000 : 60000);

	sd_format(start + clusters * in_cluster + 600 + clusters / 60, start, wide, in_cluster);
	assert(wide ? fat.clusters >= 65525 : fat.clusters >= 4085 && fat.clusters < 65525);
	sd.old = rnd(4) == 0;
	sd.fails = 0;
	fat.scattered = rnd(2);
	if (start && rnd(2)) { /* the first partition is something else */
		memcpy(sd.data[0] + 462, sd.data[0] + 446, 16);
		put_le(sd.data[0] + 446 + 8, rnd(2) ? 0 : 1 + rnd(60), 4);
	}
}

/* Returns the file's first cluster. */
static uint32_t file_on_card(const uint8_t *data, uint32_t size)
{
	const uint32_t in_first = (fat.wide ? fat.in_cluster : fat.root_sectors) * 16;
	uint32_t directory = 0, others = rnd(3) ? 1 + rnd(12) : in_first - 3 - rnd(4);

	sd_entry(0, "GRIDNET BIN", 0x08, 0, 0); /* that is what the card is called */
	if (rnd(3) == 0) {
		sd_directory("GRIDNET BIN"); /* a directory is no file */
		others--;
	}
	if (fat.wide && rnd(2)) { /* the first directory is longer than a cluster */
		directory = sd_take(1);
		sd_link(2, directory);
		others = in_first;
		while (others && sd_cluster(2)[(in_first - others) * 32]) {
			others--;
		}
	}
	while (others--) {
		char name[24];

		snprintf(name, sizeof(name), "%c%07uBIN", rnd(4) ? 'F' : 0xE5, others % 10000000);
		sd_put(0, name, data, rnd(600));
	}
	if (fat.wide && rnd(2)) { /* numbers of clusters with more than 16 bits */
		fat.used = 65500 + rnd(100);
	}
	return sd_put(directory, "GRIDNET BIN", data, size);
}

/* ----------------------------------- tests -------------------------------- */

static struct image old, new, other;
static uint32_t file_cluster;

/* Now the card gives something else than when it was checked. */
static void swap(void)
{
	static uint8_t all[sizeof(other.bytes)];
	uint32_t cluster = file_cluster;
	const uint32_t each = fat.in_cluster * 512;

	memcpy(all, other.bytes, sizeof(all));
	for (uint32_t done = 0; done < new.size; done += each) {
		const uint32_t len = new.size - done < each ? new.size - done : each;

		if (new.size <= GN_BOOT_PAGE || done + len > GN_BOOT_PAGE) {
			memcpy(sd_cluster(cluster), all + done, len);
		}
		if (fat.wide) {
			memcpy(&cluster, (uint8_t *)sd.data[fat.start + fat.reserved] + cluster * 4, 4);
		} else {
			cluster = ((uint16_t *)(void *)sd.data[fat.start + fat.reserved])[cluster];
		}
	}
	count_swapped++;
}

static void genuine(void)
{
	const uint32_t version = 1 + rnd(0xFFFFFF);
	const bool higher = rnd(3);
	const bool whole = rnd(4);
	uint32_t start;
	int how;

	make(&old, version, any_size());
	make(&new, higher ? version + 1 + rnd(1000) : version - rnd(2) * rnd(version), any_size());
	put_in_flash(&old);
	if (!whole) {
		flash[64 + rnd(old.size - 64)] ^= (uint8_t)(1 << rnd(8));
	}
	new_card();
	file_cluster = file_on_card(new.bytes, new.size);
	sd.fails = rnd(3) ? 0 : 20;
	cut_at = 0;
	bad_times = 0;
	/* The power fails some times. */
	for (unsigned i = rnd(5); i--;) {
		cut_at = 1 + rnd(new.size / GN_BOOT_PAGE * 2 + 3);
		how = power_on(200000, &start);
		assert(how == STARTED || how == NO_POWER);
		count_cuts += how == NO_POWER;
		if (how == STARTED) {
			assert(has(higher || !whole ? &new : &old));
		}
	}
	cut_at = 0;
	how = power_on(200000, &start);
	assert(how == STARTED);
	if (higher || !whole) {
		assert(has(&new) && start == new.start);
		for (uint32_t i = new.size; i < ROOM && i % GN_BOOT_PAGE; i++) {
			assert(flash[i] == 0xFF);
		}
		count_installed++;
	} else {
		assert(has(&old) && start == old.start && !changes && !said[0][0]);
	}
	/* And it does not do it again. */
	sd.fails = 0;
	assert(power_on(3000, &start) == STARTED && !changes);
	assert(start == (higher || !whole ? new.start : old.start));
	sd.there = rnd(2);
	free(sd.data);
	sd.data = calloc(sd.size, 512);
	assert(power_on(3000, &start) == STARTED && !changes && !said[0][0]);
}

static void refused(void)
{
	const bool whole = rnd(4);
	const uint32_t version = 1 + rnd(0xFFFFFF);
	uint32_t start, size, at;
	int how;

	make(&old, version, any_size());
	make(&new, version + 1 + rnd(1000), any_size());
	put_in_flash(whole ? &old : NULL);
	size = new.size;
	switch (rnd(9)) {
	case 0: /* of somebody else */
		sign(&new, strange_secret);
		break;
	case 1: /* one bit */
		at = rnd(size);
		new.bytes[at] ^= (uint8_t)(1 << rnd(8));
		break;
	case 2: /* cut off, or longer */
		size = rnd(2) ? rnd(size) : size + 1 + rnd(4000);
		break;
	case 3: /* really signed, but not for here */
		new.bytes[64 + rnd(4)]++;
		sign(&new, secret);
		break;
	case 4:
		put_le(new.bytes + 76, rnd(2) ? ADDRESS + rnd(128) : ADDRESS + size + rnd(1000), 4);
		sign(&new, secret);
		break;
	case 5:
		put_le(new.bytes + 76, new.start + 1, 4);
		sign(&new, secret);
		break;
	case 6: /* too large */
		size = ROOM + 1 + rnd(5000);
		put_le(new.bytes + 68, size, 4);
		new.size = size;
		sign(&new, secret);
		break;
	case 7:
		put_le(new.bytes + 68, rnd(2) ? rnd(UINT32_MAX) : rnd(200), 4);
		sign(&new, secret);
		break;
	default: /* nothing but the signature is wrong: S + the group's order */
		{
			static const uint8_t order[32] = {0xED, 0xD3, 0xF5, 0x5C, 0x1A, 0x63, 0x12, 0x58, 0xD6, 0x9C, 0xF7,
							  0xA2, 0xDE, 0xF9, 0xDE, 0x14, [31] = 0x10};
			unsigned carry = 0;

			for (unsigned i = 0; i < 32; i++) {
				carry += (unsigned)new.bytes[32 + i] + order[i];
				new.bytes[32 + i] = (uint8_t)carry;
				carry >>= 8;
			}
		}
		break;
	}
	new_card();
	file_on_card(new.bytes, size);
	cut_at = 0;
	how = power_on(12000, &start);
	assert(how == (whole ? STARTED : WAITS) && !changes);
	if (whole) {
		assert(has(&old) && start == old.start);
		/* A changed bit may have made its version a lower one. */
		assert(strstr(said[0], "not genuine") || !said[0][0]);
	}
	count_refused++;
}

static void exchanged_card(void)
{
	uint32_t start;
	int how;

	make(&old, 5, any_size());
	make(&new, 6, any_size());
	make(&other, 6, new.size);
	if (new.size <= GN_BOOT_PAGE) {
		return;
	}
	put_in_flash(&old);
	new_card();
	file_cluster = file_on_card(new.bytes, new.size);
	cut_at = 0;
	at_first_change = swap;
	how = power_on(12000, &start);
	assert(!at_first_change);
	if (fat.in_cluster > GN_BOOT_PAGE / 512) { /* then its first page is that of the other as well */
		assert(how == STARTED && has(&other) && start == other.start);
		return;
	}
	/* The first page of one and the rest of another: nothing that may run. */
	assert(how == WAITS && !has(&new) && !has(&other) && flash[64] == 0xFF);
	assert(strstr(said[0], "no complete"));
	/* The right one repairs it. */
	new_card();
	file_on_card(old.bytes, old.size);
	assert(power_on(12000, &start) == STARTED && has(&old) && start == old.start);
}

static void bad_flash(void)
{
	uint32_t start;
	int how;

	make(&old, 5, any_size());
	make(&new, 6, any_size());
	put_in_flash(&old);
	new_card();
	file_on_card(new.bytes, new.size);
	cut_at = 0;
	is_protected = true; /* then the old one still runs */
	how = power_on(12000, &start);
	is_protected = false;
	assert(how == STARTED && has(&old) && start == old.start);
	bad_page = rnd((new.size + GN_BOOT_PAGE - 1) / GN_BOOT_PAGE);
	bad_times = 1 + rnd(4);
	bool broken = bad_times >= 3;

	how = power_on(12000, &start);
	/* In the signature, or behind the end, a wrong bit does no harm once all has been written. */
	broken = broken && memcmp(flash + 64, new.bytes + 64, new.size - 64);
	assert(how == (broken ? BROKEN : STARTED));
	assert(broken || (!memcmp(flash + 64, new.bytes + 64, new.size - 64) && start == new.start));
	bad_times = 0;
	count_broken += broken;
}

/* Whatever is on the card: it does nothing that it must not do, and comes to an end. */
static void nonsense(void)
{
	const bool whole = rnd(2);
	uint32_t start;
	int how;

	make(&old, 5, any_size());
	make(&new, 6, any_size());
	put_in_flash(whole ? &old : NULL);
	new_card();
	file_on_card(new.bytes, new.size);
	for (unsigned i = 1 + rnd(6); i--;) {
		const uint32_t boot = fat.start, table = boot + fat.reserved, root = sd_cluster_at(2) - fat.root_sectors;
		const uint32_t sector = (const uint32_t[]){0, boot, boot, table, table, root, root + rnd(4)}[rnd(7)];
		uint8_t *p = sd.data[sector];

		switch (rnd(4)) {
		case 0:
			p[rnd(sector == boot ? 64 : 512)] = (uint8_t)rnd(256);
			break;
		case 1:
			put_le(p + 4 * rnd(sector == boot ? 16 : 128), rnd(2) ? rnd(UINT32_MAX) : rnd(100), 4);
			break;
		case 2:
			memset(p + rnd(256), rnd(2) ? 0xFF : 0, rnd(256));
			break;
		default: /* a chain that goes round in a circle */
			sd_link(2 + rnd(40), 2 + rnd(40));
			break;
		}
	}
	if (!rnd(4)) {
		sd.size = 1 + rnd(sd.size);
	}
	cut_at = 0;
	how = power_on(7000, &start);
	assert(how == STARTED || how == WAITS);
	if (how == STARTED) {
		assert(has(&new) ? start == new.start : whole && has(&old) && start == old.start);
	} else {
		assert(!whole || changes);
		count_waits++;
	}
}

int main(int argc, char **argv)
{
	uint8_t seed[32];
	int turns = 400;
	uint32_t start;

	if (argc > 1) {
		state = (uint32_t)atoi(argv[1]);
	}
	if (argc > 2) {
		turns = atoi(argv[2]);
	}
	memset(seed, 7, sizeof(seed));
	crypto_ed25519_key_pair(secret, ours, seed);
	memset(seed, 8, sizeof(seed));
	crypto_ed25519_key_pair(strange_secret, strange, seed);

	/* A new board without a card, then somebody puts one in. */
	put_in_flash(NULL);
	assert(power_on(5000, &start) == WAITS && strstr(said[1], "FAT32"));
	for (int i = 0; i < turns; i++) {
		genuine();
		refused();
		exchanged_card();
		bad_flash();
		nonsense();
		nonsense();
	}
	printf("boot: %lu installed, %lu refused, %lu losses of power, %lu cards exchanged, %lu broken, %lu of %d with nonsense wait\n",
	       count_installed, count_refused, count_cuts, count_swapped, count_broken, count_waits, 2 * turns);
	return 0;
}
