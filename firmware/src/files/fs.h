/* SPDX-License-Identifier: GPL-3.0-only */
/* What the code for the main processor needs of a file system: LittleFS on the
 * flash chip. All return at once, as far as a flash chip does. */
#ifndef GRIDNET_FS_H
#define GRIDNET_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct gn_fs {
	void *ctx;
	/* Bytes, -1 if there is no such file, -2 if that cannot be said. */
	int32_t (*size)(void *ctx, const char *path);
	/* False if there is less than that. */
	bool (*read)(void *ctx, const char *path, uint32_t at, uint8_t *data, size_t len);
	/* Makes the file, and the directories to it, if there are none. `at` is at most
	 * its size. After a power cut everything is as before or as it should be. */
	bool (*write)(void *ctx, const char *path, uint32_t at, const uint8_t *data, size_t len);
	/* True if it is not there now. An empty directory, too. */
	bool (*remove)(void *ctx, const char *path);
	/* How many files are in a directory: 0 if there is none, -2 as above. */
	int32_t (*count)(void *ctx, const char *path);
	/* The names of the files in a directory, not of the directories in it; none if
	 * there is no such directory. False if that cannot be said. */
	bool (*list)(void *ctx, const char *path, void (*each)(void *to, const char *name), void *to);
	/* In the same directory. What has the new name already is replaced, also if power
	 * fails: there is always one or the other. */
	bool (*rename)(void *ctx, const char *from, const char *to);
};

#endif
