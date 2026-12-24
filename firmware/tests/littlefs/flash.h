/* SPDX-License-Identifier: GPL-3.0-only */
/* The real LittleFS on a flash chip in memory that is set up as in the firmware.
 * Power fails during any write or erase, and leaves it half done. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fs.h"
#include "lfs.h"

#define BLOCK 4096
#define BLOCKS 1000

static uint8_t flash[BLOCKS][BLOCK];
static long cut = -1; /* so many more changes; -1: no end */
static unsigned long erased, programmed, bytes_read;
static uint32_t flash_state = 1;
static lfs_t lfs;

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
	return cut && --cut ? size : cut ? 0 : (flash_state = flash_state * 1664525u + 1013904223u) % 65521 % (size + 1);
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
	char dir[32];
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

static bool fs_list(void *ctx, const char *path, void (*each)(void *to, const char *name), void *to)
{
	struct lfs_info info;
	lfs_dir_t dir;
	int e = lfs_dir_open(&lfs, &dir, inside(path));

	(void)ctx;
	if (e) {
		return e == LFS_ERR_NOENT;
	}
	while ((e = lfs_dir_read(&lfs, &dir, &info)) > 0) {
		if (info.type == LFS_TYPE_REG) {
			each(to, info.name);
		}
	}
	return !lfs_dir_close(&lfs, &dir) && !e;
}

static bool fs_rename(void *ctx, const char *from, const char *to)
{
	(void)ctx;
	return !lfs_rename(&lfs, inside(from), inside(to));
}

static const struct gn_fs flash_fs = {NULL, fs_size, fs_read, fs_write, fs_remove, fs_count, fs_list, fs_rename};

static bool mounted;

/* After a power cut, or for the first time. */
static void flash_mount(void)
{
	if (mounted) {
		lfs_unmount(&lfs);
	}
	cut = -1;
	mounted = true;
	check(!lfs_mount(&lfs, &config), "does not mount any more");
}

static void flash_clear(void)
{
	if (mounted) {
		lfs_unmount(&lfs);
	}
	mounted = false;
	cut = -1;
	memset(flash, 0xFF, sizeof(flash));
	check(!lfs_format(&lfs, &config), "format");
	flash_mount();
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
