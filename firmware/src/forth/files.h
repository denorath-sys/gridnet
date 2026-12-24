/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The files of applications, on the flash chip (docs/firmware-arch.md, "Forth
 * VM"). A file is a row of lines, each of up to 255 bytes. To change one, or to add
 * one, does not touch the others, and after a power cut it is there or it is not.
 *
 * Every 16 lines are a file in LittleFS, just as large as a block of the chip:
 *
 *     /lfs/apps/SHOP/ORDERS.00     lines 0 to 15, of 256 bytes: length, text
 *     /lfs/apps/SHOP/ORDERS.01     lines 16 to 31
 *
 * An application says only ORDERS. The rest is from here, so it gets at no other's.
 */
#ifndef GRIDNET_FILES_H
#define GRIDNET_FILES_H

#include "app.h"

#define GN_FILES_LINE 256
#define GN_FILES_LINES 16 /* in each part */
#define GN_FILES_PARTS 64 /* of all files of an application together: 256 KB */
#define GN_FILES_PATH 32

struct gn_files_fs {
	void *ctx;
	/* Bytes, -1 if there is no such file, -2 if that cannot be said. */
	int32_t (*size)(void *ctx, const char *path);
	bool (*read)(void *ctx, const char *path, uint32_t at, uint8_t *data, size_t len);
	/* Makes the file, and the directories to it, if there are none. After a power
	 * cut everything is as before or as it should be. */
	bool (*write)(void *ctx, const char *path, uint32_t at, const uint8_t *data, size_t len);
	/* True if it is not there now. */
	bool (*remove)(void *ctx, const char *path);
	/* How many files are in a directory: 0 if there is none, -2 as above. */
	int32_t (*count)(void *ctx, const char *path);
};

struct gn_files {
	struct gn_files_fs fs;
	struct gn_app_name app;
	/* Private. The file used last, for finding out how long one is takes a while. So
	 * nobody else may change this application's files meanwhile. */
	struct gn_app_name known;
	int32_t known_lines;
	uint8_t line[GN_FILES_LINE];
};

/* What struct gn_forth_host asks for, `files` being a struct gn_files. */
int32_t gn_files_lines(void *files, const struct gn_app_name *file); /* -1: error */
bool gn_files_get(void *files, const struct gn_app_name *file, uint32_t line, uint8_t *text, size_t *len);
/* `line` is at most the number of lines there are. */
bool gn_files_put(void *files, const struct gn_app_name *file, uint32_t line, const uint8_t *text, size_t len);
bool gn_files_erase(void *files, const struct gn_app_name *file);

#endif
