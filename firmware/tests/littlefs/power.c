/* SPDX-License-Identifier: GPL-3.0-only */
/* src/forth/files.c on the real LittleFS, on a flash chip in memory that is set up
 * as in the firmware. Power fails during any write or erase, and leaves it half
 * done. After that each file has to be as it was before, or as it should have become.
 * LittleFS is not in this repository: make littlefs LITTLEFS=/where/it/is */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "files.h"
#include "lfs.h"

#define BLOCK 4096
#define BLOCKS 400
#define MOST 200 /* lines of a file in this test */

static uint8_t flash[BLOCKS][BLOCK];
static long cut = -1; /* so many more changes; -1: no end */
static unsigned long erased, programmed, bytes_read;
static uint32_t state = 1;
static lfs_t lfs;

static uint32_t rnd(uint32_t limit)
{
	state = state * 1664525u + 1013904223u;
	return (state >> 8) % limit;
}

static void check(bool ok, const char *what)
{
	if (!ok) {
		printf("%s\n", what);
		exit(1);
	}
}

static int bd_read(const struct lfs_config *c, lfs_block_t b, lfs_off_t at, void *data, lfs_size_t size)
{
	(void)c;
	memcpy(data, flash[b] + at, size);
	bytes_read += size;
	return cut ? 0 : LFS_ERR_IO;
}

/* How much of a change of `size` is done. */
static lfs_size_t power(lfs_size_t size)
{
	if (cut < 0) {
		return size;
	}
	return cut && --cut ? size : cut ? 0 : rnd(size + 1);
}

static int bd_prog(const struct lfs_config *c, lfs_block_t b, lfs_off_t at, const void *data, lfs_size_t size)
{
	const uint8_t *d = data;
	lfs_size_t n = cut ? power(size) : 0;

	(void)c;
	for (lfs_size_t i = 0; i < n; i++) {
		check(flash[b][at + i] == 0xFF, "written without erasing");
		flash[b][at + i] = d[i];
	}
	programmed += n;
	return cut ? 0 : LFS_ERR_IO;
}

static int bd_erase(const struct lfs_config *c, lfs_block_t b)
{
	(void)c;
	if (cut) {
		memset(flash[b], 0xFF, power(BLOCK));
		erased++;
	}
	return cut ? 0 : LFS_ERR_IO;
}

static int bd_sync(const struct lfs_config *c)
{
	(void)c;
	return cut ? 0 : LFS_ERR_IO;
}

static const struct lfs_config config = {
	.read = bd_read, .prog = bd_prog, .erase = bd_erase, .sync = bd_sync, .read_size = 16, .prog_size = 16,
	.block_size = BLOCK, .block_count = BLOCKS, .block_cycles = 512, .cache_size = 256, .lookahead_size = 32,
};

static const char *inside(const char *path)
{
	check(!strncmp(path, "/lfs/", 5), "path");
	return path + 4;
}

static int32_t fs_size(void *ctx, const char *path)
{
	struct lfs_info info;
	int e = lfs_stat(&lfs, inside(path), &info);

	(void)ctx;
	return e == LFS_ERR_NOENT ? -1 : e ? -2 : (int32_t)info.size;
}

static bool fs_read(void *ctx, const char *path, uint32_t at, uint8_t *data, size_t len)
{
	lfs_file_t file;
	bool ok;

	(void)ctx;
	if (lfs_file_open(&lfs, &file, inside(path), LFS_O_RDONLY)) {
		return false;
	}
	ok = lfs_file_seek(&lfs, &file, (lfs_soff_t)at, LFS_SEEK_SET) >= 0 &&
	     lfs_file_read(&lfs, &file, data, (lfs_size_t)len) == (lfs_ssize_t)len;
	return !lfs_file_close(&lfs, &file) && ok;
}

static bool fs_write(void *ctx, const char *path, uint32_t at, const uint8_t *data, size_t len)
{
	lfs_file_t file;
	char dir[GN_FILES_PATH];
	bool ok;

	(void)ctx;
	path = inside(path);
	for (size_t i = 1; path[i]; i++) {
		if (path[i] == '/') {
			memcpy(dir, path, i);
			dir[i] = 0;
			lfs_mkdir(&lfs, dir);
		}
	}
	if (lfs_file_open(&lfs, &file, path, LFS_O_RDWR | LFS_O_CREAT)) {
		return false;
	}
	ok = lfs_file_seek(&lfs, &file, (lfs_soff_t)at, LFS_SEEK_SET) >= 0 &&
	     lfs_file_write(&lfs, &file, data, (lfs_size_t)len) == (lfs_ssize_t)len;
	return !lfs_file_close(&lfs, &file) && ok;
}

static bool fs_remove(void *ctx, const char *path)
{
	int e = lfs_remove(&lfs, inside(path));

	(void)ctx;
	return !e || e == LFS_ERR_NOENT;
}

static int32_t fs_count(void *ctx, const char *path)
{
	struct lfs_info info;
	lfs_dir_t dir;
	int32_t n = 0;
	int e = lfs_dir_open(&lfs, &dir, inside(path));

	(void)ctx;
	if (e) {
		return e == LFS_ERR_NOENT ? 0 : -2;
	}
	while ((e = lfs_dir_read(&lfs, &dir, &info)) > 0) {
		n += info.type == LFS_TYPE_REG;
	}
	return lfs_dir_close(&lfs, &dir) || e ? -2 : n;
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

static void cost(const char *what, unsigned long times)
{
	/* W25Q64JV: erasing a sector 45 ms (at most 400), writing a page of 256 0.4 ms (3).
	 * Reading at some 2 MB a second. */
	double ms = (double)erased * 45 + (double)programmed / 256 * 0.4 + (double)bytes_read / 2000;

	printf("%-34s %.2f erased, %4lu bytes written, %6lu read: %.0f ms\n", what, (double)erased / (double)times,
	       programmed / times, bytes_read / times, ms / (double)times);
	erased = programmed = bytes_read = 0;
}

int main(void)
{
	unsigned long cuts = 0, done = 0, kept = 0;

	memset(flash, 0xFF, sizeof(flash));
	check(!lfs_format(&lfs, &config) && !lfs_mount(&lfs, &config), "format");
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
			cut = -1;
			lfs_unmount(&lfs);
			files.known.c[0] = 0;
			check(!lfs_mount(&lfs, &config), "does not mount any more");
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
