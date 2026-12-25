/* SPDX-License-Identifier: GPL-3.0-only */
/* Applications on an SD card: listing and copying them, from cards of all kinds, from ones that
 * are pulled out or full of nonsense, and beside other things on the bus. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>

#include "card_apps.h"
#include "sdcard.h"

#define __udivdi3 test_udiv
#define __divdi3 test_div
#define __moddi3 test_mod
#include "../terminal/src/divide.c"

static uint32_t state = 1;
static bool selected, slow;
static unsigned long waited, exchanged, listed, copied, nonsense_listed;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

static void fail(const char *why, ...)
{
	va_list args;

	va_start(args, why);
	vfprintf(stderr, why, args);
	va_end(args);
	abort();
}

/* ---------------------------------- the bus ------------------------------- */

static void on_speed(void *ctx, bool fast)
{
	(void)ctx;
	slow = !fast;
}

static void on_select(void *ctx, bool on)
{
	(void)ctx;
	selected = on;
}

static uint8_t on_exchange(void *ctx, uint8_t out)
{
	(void)ctx;
	exchanged++;
	if (!selected) {
		sd.clocks += 8;
		return 0xFF;
	}
	if (!sd.there) {
		return 0xFF;
	}
	assert(slow || sd.ready); /* one that has just been put in is slow */
	return sd_byte(out);
}

static void on_wait(void *ctx)
{
	(void)ctx;
	waited++;
}

static struct gn_card_apps apps = {.host = {NULL, on_speed, on_select, on_exchange, on_wait}};

/* Others use the bus between any two calls. */
static bool begin(void)
{
	const bool ok = gn_card_apps_begin(&apps);

	assert(!selected);
	return ok;
}

static int32_t size_of_file(const char *path)
{
	const int32_t n = gn_card_apps_size(&apps, path);

	assert(!selected);
	return n;
}

static bool read_file(const char *path, uint32_t at, uint8_t *data, size_t len)
{
	const bool ok = gn_card_apps_read(&apps, path, at, data, len);

	assert(!selected);
	return ok;
}

static bool list(void (*each)(void *to, const char *name), void *to)
{
	const bool ok = gn_card_apps_list(&apps, each, to);

	assert(!selected);
	return ok;
}

/* --------------------------------- the card ------------------------------- */

#define FILES 60
static uint8_t text[FILES][5000];
static uint32_t size[FILES];
static unsigned files;
static uint32_t directory;

static void new_card(void)
{
	const bool wide = rnd(3) == 0;
	const uint32_t in_cluster = 1u << rnd(wide ? 2 : 4), start = rnd(3) ? 63 + rnd(5000) : 0;
	const uint32_t clusters = wide ? 66500 + rnd(3000) : 4200 + rnd(rnd(2) ? 3000 : 60000);

	sd_format(start + clusters * in_cluster + 600 + clusters / 60, start, wide, in_cluster);
	sd_power_up();
	sd.old = rnd(4) == 0;
	sd.fails = 0;
	fat.scattered = rnd(2);
	files = 0;
	directory = 0;
}

static uint32_t follow(uint32_t cluster)
{
	const uint8_t *link = (const uint8_t *)sd.data[fat.start + fat.reserved] + cluster * (fat.wide ? 4 : 2);

	return link[0] | (uint32_t)link[1] << 8 | (fat.wide ? (uint32_t)link[2] << 16 | (uint32_t)link[3] << 24 : 0);
}

/* The directory, with some entries that are no applications. It grows from cluster to cluster. */
static void fill(unsigned how_many)
{
	const uint32_t in_first = fat.in_cluster * 16;
	uint32_t last;
	unsigned used = 2;

	sd_entry(0, "APPS       ", GN_CARD_LABEL, 0, 0);
	if (rnd(2)) {
		sd_entry(0, "APPS       ", 0, 0, 0);
	}
	if (fat.wide && rnd(2)) {
		fat.used = 65500 + rnd(100);
	}
	last = directory = sd_directory("APPS       ");
	for (files = 0; files < how_many;) {
		char name[12];
		const unsigned kind = rnd(6);

		if (used == in_first) {
			const uint32_t more = sd_take(1);

			sd_link(last, more);
			last = more;
			used = 0;
		}
		used++;
		if (!kind) { /* deleted, or a part of a long name, or another directory */
			const uint8_t what = (const uint8_t[]){0, 0x0F, 0x10}[rnd(3)];

			sd_entry(last, what ? "FILE00  FTH" : "\xE5ILE00  FTH", what, 0, 77);
			continue;
		}
		snprintf(name, sizeof(name), "FILE%02u  FTH", files);
		size[files] = rnd(4) ? rnd(sizeof(text[0]) + 1) : 512 * rnd(9);
		for (uint32_t i = 0; i < size[files]; i++) {
			text[files][i] = (uint8_t)rnd(256);
		}
		sd_put(last, name, text[files], size[files]);
		files++;
	}
	if (used == in_first) {
		assert(follow(last) >= (fat.wide ? 0x0FFFFFF8u : 0xFFF8u)); /* nothing says that this is the end but the table */
	}
}

static bool seen[FILES];

static void each(void *to, const char *name)
{
	unsigned n;
	char end;

	assert(strlen(name) <= 12);
	if (!to) {
		nonsense_listed++;
		return;
	}
	assert(sscanf(name, "FILE%2u.FT%c", &n, &end) == 2 && end == 'H' && strlen(name) == 10 && n < files && !seen[n]);
	seen[n] = true;
	++*(unsigned *)to;
}

static const char *path_of(unsigned n)
{
	static char path[32];

	snprintf(path, sizeof(path), "/SD:/apps/FILE%02u.FTH", n);
	return path;
}

static void check(unsigned n)
{
	uint8_t data[256 + 8];

	assert(size_of_file(path_of(n)) == (int32_t)size[n]);
	for (uint32_t at = 0; at < size[n];) {
		const uint32_t len = size[n] - at < 256 ? size[n] - at : 256;

		memset(data, 0x5A, sizeof(data));
		assert(read_file(path_of(n), at, data, len));
		assert(!memcmp(data, text[n] + at, len) && data[len] == 0x5A);
		at += len;
	}
	assert(!read_file(path_of(n), size[n], data, 1));
	assert(!read_file(path_of(n), 0, data, (size_t)size[n] + 1));
	assert(!read_file(path_of(n), UINT32_MAX, data, 2));
	copied++;
}

/* ----------------------------------- tests -------------------------------- */

static void good_card(void)
{
	unsigned count = 0;

	new_card();
	fill(rnd(3) ? rnd(12) : rnd(FILES + 1));
	sd.fails = rnd(3) ? 0 : 20;
	assert(begin());
	memset(seen, 0, sizeof(seen));
	assert(list(each, &count) && count == files);
	listed += count;
	for (unsigned i = 0; files && i < 3; i++) {
		check(rnd(files));
	}
	assert(size_of_file("/SD:/apps/NOT.FTH") == -1);
	assert(size_of_file("/SD:/apps/FILE00.NEW") == -1);
}

static void none(void)
{
	unsigned count = 0;
	uint8_t byte;

	new_card(); /* without the directory */
	assert(begin());
	assert(list(each, &count) && !count);
	assert(size_of_file("/SD:/apps/A.FTH") == -1 && !read_file("/SD:/apps/A.FTH", 0, &byte, 1));
	if (rnd(2)) {
		sd.there = false;
	} else {
		sd.size = rnd(2) ? 0 : fat.start; /* it answers, but no more */
	}
	sd_power_up();
	assert(!begin());
	assert(size_of_file("/SD:/apps/A.FTH") == -1);
}

/* Pulled out while it is read, and perhaps another one put in. */
static void pulled_out(void)
{
	unsigned count = 0;
	uint8_t data[256];

	new_card();
	fill(5 + rnd(5));
	assert(begin());
	size[0] = (uint32_t)size_of_file(path_of(0));
	if (size[0] > 1024) {
		assert(read_file(path_of(0), 0, data, 256));
		sd.there = false;
		assert(!read_file(path_of(0), 512, data, 256));
		assert(!read_file(path_of(0), 0, data, 256)); /* nor what it had before */
	}
	sd.there = false;
	assert(!list(each, &count));
	new_card();
	fill(1 + rnd(5));
	assert(begin());
	memset(seen, 0, sizeof(seen));
	assert(list(each, &count) && count == files);
	check(rnd(files));
}

static void nonsense(void)
{
	const unsigned long before = exchanged;

	new_card();
	fill(1 + rnd(30));
	for (unsigned i = 1 + rnd(6); i--;) {
		const uint32_t boot = fat.start, table = boot + fat.reserved, root = sd_cluster_at(2) - fat.root_sectors;
		const uint32_t sector = (const uint32_t[]){0, boot, table, table, root, sd_cluster_at(directory)}[rnd(6)];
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
			sd_link(directory, directory);
			break;
		}
	}
	if (!rnd(4)) {
		sd.size = 1 + rnd(sd.size);
	}
	if (begin()) {
		uint8_t data[256 + 1];

		list(each, NULL);
		for (unsigned i = 0; i < 4; i++) {
			const unsigned n = rnd(files);
			const int32_t s = size_of_file(path_of(n));

			data[256] = 0x5A;
			for (uint32_t at = 0; s > 0 && at + 256 <= (uint32_t)s && at < 65536; at += 256) {
				if (!read_file(path_of(n), at, data, 256)) {
					break;
				}
			}
			assert(data[256] == 0x5A);
		}
	}
	assert(exchanged - before < 7 * 5000000ul); /* seven times through a directory at most */
}

static uint64_t any(void)
{
	const uint64_t v = (uint64_t)rnd(UINT32_MAX) << 32 | rnd(UINT32_MAX);

	return rnd(8) ? v >> rnd(64) : v | 1ull << 63;
}

static void division(void)
{
	for (int i = 0; i < 300000; i++) {
		const uint64_t a = rnd(20) ? any() : UINT64_MAX, b = any() | !rnd(3);
		const int64_t c = (int64_t)a, d = rnd(2) ? (int64_t)b : -(int64_t)(b >> 1);

		if (b) {
			assert(test_udiv(a, b) == a / b);
		}
		if (d && !(c == INT64_MIN && d == -1)) {
			assert(test_div(c, d) == c / d && test_mod(c, d) == c % d);
		}
	}
}

int main(int argc, char **argv)
{
	if (argc > 1) {
		state = (uint32_t)atoi(argv[1]);
	}
	division();
	for (int i = 0; i < 150; i++) {
		good_card();
		none();
		pulled_out();
		nonsense();
		nonsense();
	}
	printf("card: %lu applications listed, %lu copied, %lu names on cards with nonsense\n", listed, copied, nonsense_listed);
	return 0;
}
