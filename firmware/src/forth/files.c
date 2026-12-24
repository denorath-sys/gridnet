/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The parts of a file follow each other without a gap, and all but the last are
 * full, or it would not take a binary search to find the end. Without part 0 there
 * is no file: erasing begins with that one, so a power cut cannot leave half of a
 * file. What else is left then goes before a new file of that name begins.
 */
#include "files.h"

#include <string.h>

/* "/lfs/apps/SHOP/ORDERS.0A", or without a file the directory. */
static const char *path_to(const struct gn_files *f, const struct gn_app_name *file, uint32_t part,
			   char path[GN_FILES_PATH])
{
	static const char hex[] = "0123456789ABCDEF";
	size_t n = sizeof("/lfs/apps/") - 1;

	memcpy(path, "/lfs/apps/", n);
	for (size_t i = 0; i < GN_APP_NAME_SIZE && f->app.c[i]; i++) {
		path[n++] = (char)f->app.c[i];
	}
	if (file) {
		path[n++] = '/';
		for (size_t i = 0; i < GN_APP_NAME_SIZE && file->c[i]; i++) {
			path[n++] = (char)file->c[i];
		}
		path[n++] = '.';
		path[n++] = hex[part / 16 % 16];
		path[n++] = hex[part % 16];
	}
	path[n] = 0;
	return path;
}

static int32_t size_of(const struct gn_files *f, const struct gn_app_name *file, uint32_t part)
{
	char path[GN_FILES_PATH];

	return f->fs.size(f->fs.ctx, path_to(f, file, part, path));
}

static int32_t count_lines(const struct gn_files *f, const struct gn_app_name *file)
{
	uint32_t there = 0, not_there = GN_FILES_PARTS;
	int32_t size = size_of(f, file, 0), s;

	if (size < 0) {
		return size == -1 ? 0 : -1;
	}
	while (not_there - there > 1) {
		uint32_t middle = (there + not_there) / 2;

		s = size_of(f, file, middle);
		if (s >= 0) {
			there = middle;
			size = s;
		} else if (s == -1) {
			not_there = middle;
		} else {
			return -1;
		}
	}
	if (size > GN_FILES_LINES * GN_FILES_LINE) {
		return -1; /* not from here */
	}
	return (int32_t)there * GN_FILES_LINES + size / GN_FILES_LINE;
}

int32_t gn_files_lines(void *files, const struct gn_app_name *file)
{
	struct gn_files *f = files;

	if (memcmp(&f->known, file, sizeof(*file))) {
		f->known_lines = count_lines(f, file);
		f->known = *file;
	}
	if (f->known_lines < 0) {
		f->known.c[0] = 0; /* ask again */
		return -1;
	}
	return f->known_lines;
}

bool gn_files_get(void *files, const struct gn_app_name *file, uint32_t line, uint8_t *text, size_t *len)
{
	struct gn_files *f = files;
	char path[GN_FILES_PATH];

	if (!f->fs.read(f->fs.ctx, path_to(f, file, line / GN_FILES_LINES, path), line % GN_FILES_LINES * GN_FILES_LINE,
			f->line, GN_FILES_LINE)) {
		return false;
	}
	*len = f->line[0];
	memcpy(text, f->line + 1, *len);
	return true;
}

static bool remove_parts(const struct gn_files *f, const struct gn_app_name *file)
{
	char path[GN_FILES_PATH];

	for (uint32_t part = 0; part < GN_FILES_PARTS; part++) {
		int32_t size = size_of(f, file, part);

		if (size == -2 || (size >= 0 && !f->fs.remove(f->fs.ctx, path_to(f, file, part, path)))) {
			return false;
		}
	}
	return true;
}

bool gn_files_put(void *files, const struct gn_app_name *file, uint32_t line, const uint8_t *text, size_t len)
{
	struct gn_files *f = files;
	char path[GN_FILES_PATH];
	bool next = !memcmp(&f->known, file, sizeof(*file)) && (int32_t)line == f->known_lines;
	uint32_t part = line / GN_FILES_LINES;

	if (len >= GN_FILES_LINE || part >= GN_FILES_PARTS) {
		return false;
	}
	if (next) {
		f->known.c[0] = 0; /* until it is there */
	}
	if (!line && size_of(f, file, 0) < 0 && !remove_parts(f, file)) {
		return false;
	}
	if (line % GN_FILES_LINES == 0 && size_of(f, file, part) < 0) { /* a new part */
		int32_t parts = f->fs.count(f->fs.ctx, path_to(f, NULL, 0, path));

		if (parts < 0 || parts >= GN_FILES_PARTS) {
			return false;
		}
	}
	memset(f->line, 0, sizeof(f->line));
	f->line[0] = (uint8_t)len;
	memcpy(f->line + 1, text, len);
	if (!f->fs.write(f->fs.ctx, path_to(f, file, part, path), line % GN_FILES_LINES * GN_FILES_LINE, f->line,
			 GN_FILES_LINE)) {
		return false;
	}
	if (next) {
		f->known = *file;
		f->known_lines++;
	}
	return true;
}

bool gn_files_erase(void *files, const struct gn_app_name *file)
{
	struct gn_files *f = files;

	f->known.c[0] = 0;
	return remove_parts(f, file);
}
