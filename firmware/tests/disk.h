/* SPDX-License-Identifier: GPL-3.0-only */
/* A small file system in memory for the stress programs. Power fails before or after
 * any change: then `cut` is 0, and nothing works until it is set anew. */
#include <stdlib.h>
#include <string.h>

#include "fs.h"

#define DISK_FILES 800
#define DISK_FILE 4096

struct disk {
	long cut; /* so many changes until the power fails, -1: never */
	bool broken; /* every change is said to have failed, though half of them have not */
	unsigned long writes;
	int last, used; /* only to find them faster */
	struct {
		char path[32];
		int32_t size;
		uint8_t *data;
	} file[DISK_FILES];
};

static int disk_find(struct disk *d, const char *path)
{
	for (int k = 0; k < d->used; k++) {
		const int i = (d->last + k) % d->used; /* mostly the same again */

		if (d->file[i].data && !strcmp(d->file[i].path, path)) {
			d->last = i;
			return i;
		}
	}
	return -1;
}

static int32_t disk_size(void *ctx, const char *path)
{
	struct disk *d = ctx;
	int i = disk_find(d, path);

	return !d->cut ? -2 : i < 0 ? -1 : d->file[i].size;
}

static bool disk_read(void *ctx, const char *path, uint32_t at, uint8_t *data, size_t len)
{
	struct disk *d = ctx;
	int i = disk_find(d, path);

	if (!d->cut || i < 0 || at + len > (size_t)d->file[i].size) {
		return false;
	}
	memcpy(data, d->file[i].data + at, len);
	return true;
}

static bool disk_change(struct disk *d)
{
	d->writes++;
	return !d->broken && (d->cut < 0 || --d->cut);
}

static bool disk_write(void *ctx, const char *path, uint32_t at, const uint8_t *data, size_t len)
{
	struct disk *d = ctx;
	int i = disk_find(d, path);

	if (!d->cut || (!disk_change(d) && !(d->broken && d->writes & 1))) {
		return false;
	}
	for (int k = 0; i < 0; k++) {
		if (k == DISK_FILES) {
			abort();
		}
		if (!d->file[k].data) {
			i = k;
			d->used = k < d->used ? d->used : k + 1;
			memcpy(d->file[i].path, path, strlen(path) + 1);
			d->file[i].size = 0;
			d->file[i].data = malloc(DISK_FILE);
		}
	}
	if (at > (uint32_t)d->file[i].size || at + len > DISK_FILE) {
		return false; /* nobody should ask for that */
	}
	memcpy(d->file[i].data + at, data, len);
	if ((int32_t)(at + len) > d->file[i].size) {
		d->file[i].size = (int32_t)(at + len);
	}
	return disk_change(d); /* or it has happened, but nobody was told */
}

static bool disk_remove(void *ctx, const char *path)
{
	struct disk *d = ctx;
	int i = disk_find(d, path);

	if (!d->cut || (!disk_change(d) && !(d->broken && d->writes & 1))) {
		return false;
	}
	if (i >= 0) {
		free(d->file[i].data);
		d->file[i].data = NULL;
	}
	return disk_change(d);
}

static bool disk_list(void *ctx, const char *path, void (*each)(void *to, const char *name), void *to)
{
	struct disk *d = ctx;
	const size_t len = strlen(path);

	for (int i = 0; d->cut && i < d->used; i++) {
		const char *p = d->file[i].path;

		if (d->file[i].data && !strncmp(p, path, len) && p[len] == '/' && !strchr(p + len + 1, '/')) {
			each(to, p + len + 1);
		}
	}
	return d->cut != 0;
}

static void disk_one_more(void *to, const char *name)
{
	(void)name;
	++*(int32_t *)to;
}

static int32_t disk_count(void *ctx, const char *path)
{
	int32_t n = 0;

	return disk_list(ctx, path, disk_one_more, &n) ? n : -2;
}

static bool disk_rename(void *ctx, const char *from, const char *to)
{
	struct disk *d = ctx;
	int old = disk_find(d, to), i = disk_find(d, from);

	if (!d->cut || i < 0 || (!disk_change(d) && !(d->broken && d->writes & 1))) {
		return false;
	}
	if (old >= 0) {
		free(d->file[old].data);
		d->file[old].data = NULL;
	}
	memcpy(d->file[i].path, to, strlen(to) + 1);
	return disk_change(d);
}

static struct gn_fs disk_fs(struct disk *d)
{
	return (struct gn_fs){d, disk_size, disk_read, disk_write, disk_remove, disk_count, disk_list, disk_rename};
}

static void disk_clear(struct disk *d)
{
	for (int i = 0; i < DISK_FILES; i++) {
		free(d->file[i].data);
	}
	memset(d, 0, sizeof(*d));
	d->cut = -1;
}
