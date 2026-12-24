/* SPDX-License-Identifier: GPL-3.0-only */
/* src/forth/files.c on the real LittleFS, with power cuts. After each, a file has to
 * be as it was before, or as it should have become.
 * LittleFS is not in this repository: make littlefs LITTLEFS=/where/it/is */
#include "files.h"
#include "flash.h"

#define MOST 200 /* lines of a file in this test */

static uint32_t state = 1;

static uint32_t rnd(uint32_t limit)
{
	state = state * 1664525u + 1013904223u;
	return (state >> 8) % limit;
}

static struct gn_files files = {{0, fs_size, fs_read, fs_write, fs_remove, fs_count}, {"SHOP"}, {{0}}, 0, {0}};
static const struct gn_app_name names[] = {{"ORDERS"}, {"STOCK"}, {"CONFIG-1"}};

struct model {
	int32_t lines;
	uint32_t text[MOST];
} now[3], before;

static bool same(const struct gn_app_name *name, const struct model *m)
{
	uint8_t text[256];
	size_t len;
	uint32_t v;

	files.known.c[0] = (uint8_t)(rnd(2) ? files.known.c[0] : 0);
	if (gn_files_lines(&files, name) != m->lines) {
		return false;
	}
	for (int32_t i = 0; i < m->lines; i++) {
		check(gn_files_get(&files, name, (uint32_t)i, text, &len), "cannot be read");
		memcpy(&v, text, sizeof(v));
		if (len != 4 + v % 250 || v != m->text[i]) {
			return false;
		}
	}
	return true;
}

static bool put(unsigned file, uint32_t line, uint32_t v)
{
	uint8_t text[256];

	memset(text, (int)v, sizeof(text));
	memcpy(text, &v, sizeof(v));
	return gn_files_put(&files, &names[file], line, text, 4 + v % 250);
}

int main(void)
{
	unsigned long cuts = 0, done = 0, kept = 0;

	flash_clear();
	for (unsigned round = 0; round < 6000; round++) {
		unsigned file = rnd(3), what = rnd(40);
		struct model *m = &now[file];
		bool ok;

		before = *m;
		cut = rnd(3) ? -1 : (long)(1 + rnd(12));
		if (!what || m->lines == MOST) {
			m->lines = 0;
			ok = gn_files_erase(&files, &names[file]);
		} else {
			uint32_t line = what < 12 && m->lines ? rnd((uint32_t)m->lines) : (uint32_t)m->lines;

			m->text[line] = rnd(1u << 24);
			m->lines += line == (uint32_t)m->lines;
			ok = put(file, line, m->text[line]);
		}
		check(ok || !cut, "failed without a power cut");
		if (!cut) {
			cuts++;
			files.known.c[0] = 0;
			flash_mount();
			if (same(&names[file], m)) {
				done++;
			} else {
				check(!ok, "said to be done, but is not there");
				*m = before;
				kept++;
			}
		}
		cut = -1;
		if (round % 8 == 0 || !ok) {
			for (unsigned i = 0; i < 3; i++) {
				check(same(&names[i], &now[i]), "a file is not as it should be");
			}
		}
	}
	printf("%lu power cuts, %lu times as before, %lu times as it should become\n", cuts, kept, done);

	for (unsigned i = 0; i < 3; i++) {
		check(gn_files_erase(&files, &names[i]), "erase");
	}
	erased = programmed = bytes_read = 0;
	for (uint32_t i = 0; i < 800; i++) {
		check(gn_files_lines(&files, &names[0]) == (int32_t)i && put(0, i, i), "put");
	}
	cost("add a line, 800 times", 800);
	for (uint32_t i = 0; i < 800; i++) {
		check(put(0, rnd(800), i), "put");
	}
	cost("change any of 800 lines", 800);
	for (uint32_t i = 0; i < 800; i++) {
		uint8_t text[256];
		size_t len;

		check(gn_files_lines(&files, &names[0]) == 800 && gn_files_get(&files, &names[0], i, text, &len), "get");
	}
	cost("read a line", 800);
	for (uint32_t i = 0; i < 800; i++) {
		check(gn_files_lines(&files, &names[i % 2]) == (i % 2 ? 0 : 800), "lines");
	}
	cost("how many, of another file", 800);
	check(gn_files_erase(&files, &names[0]), "erase");
	cost("erase the file of 800 lines", 1);
	lfs_unmount(&lfs);
	return 0;
}
