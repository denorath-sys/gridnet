/* SPDX-License-Identifier: GPL-3.0-only */
#include "apps.h"
#include "text.h"

#include <string.h>

enum { STEPS = 300 }; /* at once: some ms, for the ESP32-C3 does not wait long */
enum { ROW = 96, SCREEN = GN_FORTH_ROWS * ROW, MEMORY = GN_FORTH_MEMORY_MAX - SCREEN }; /* 3 lines for each row */
enum { ALL_ROWS = (1 << GN_FORTH_ROWS) - 1 };
enum { PATH = 32, CHUNK = 256 };

static const char here[] = "/lfs/apps/", card_path[] = "/SD:/apps/";

static bool same(const struct gn_app_name *a, const struct gn_app_name *b)
{
	return !memcmp(a->c, b->c, GN_APP_NAME_SIZE);
}

/* Both directories have names of the same length. */
static const char *path_to(char path[PATH], const char *dir, const struct gn_app_name *name, const char *end)
{
	size_t n = sizeof(here) - 1;

	memcpy(path, dir, n);
	for (size_t i = 0; name && i < GN_APP_NAME_SIZE && name->c[i]; i++) {
		path[n++] = (char)name->c[i];
	}
	n -= !name; /* the directory itself */
	memcpy(path + n, end, strlen(end) + 1);
	return path;
}

static int32_t size_of(const struct gn_apps *a, const char *dir, const struct gn_app_name *name, const char *end)
{
	char path[PATH];

	return a->archive->fs.size(a->archive->fs.ctx, path_to(path, dir, name, end));
}

static bool remove_it(const struct gn_apps *a, const struct gn_app_name *name, const char *end)
{
	char path[PATH];

	return a->archive->fs.remove(a->archive->fs.ctx, path_to(path, here, name, end));
}

/* ------------------------------- its screen ------------------------------- */

static uint32_t place(const struct gn_apps *a, unsigned y)
{
	return MEMORY + (a->top + y) % GN_FORTH_ROWS * ROW;
}

static void put_cells(struct gn_apps *a, unsigned x, unsigned y, const uint8_t *cells, size_t len)
{
	uint8_t line[GN_FORTH_LINE];

	a->dirty |= 1u << y;
	while (len) {
		const uint32_t addr = place(a, y) + x / GN_FORTH_LINE * GN_FORTH_LINE;
		const size_t from = x % GN_FORTH_LINE, n = len < GN_FORTH_LINE - from ? len : GN_FORTH_LINE - from;

		if (!a->host.read(a->host.ctx, addr, line)) {
			memset(line, '?', sizeof(line));
		}
		memcpy(line + from, cells, n);
		a->host.write(a->host.ctx, addr, line); /* if this fails, so does the application soon */
		cells += n;
		x += (unsigned)n;
		len -= n;
	}
}

static void clear_row(struct gn_apps *a, unsigned y)
{
	uint8_t cells[GN_FORTH_COLUMNS];

	memset(cells, ' ', sizeof(cells));
	put_cells(a, 0, y, cells, sizeof(cells));
}

static void on_clear(void *ctx)
{
	struct gn_apps *a = ctx;

	a->x = a->y = 0;
	for (unsigned y = 0; y < GN_FORTH_ROWS; y++) {
		clear_row(a, y);
	}
}

static void on_screen(void *ctx, unsigned x, unsigned y, const uint8_t *text, size_t len)
{
	uint8_t cells[GN_FORTH_COLUMNS];
	const uint8_t *const end = text + len;
	size_t n = 0;

	while (text < end && x + n < GN_FORTH_COLUMNS) {
		cells[n++] = gn_text_cell(gn_text_next(&text, end));
	}
	put_cells(ctx, x, y, cells, n);
}

/* The bottom row scrolls only when something comes after it. */
static void scroll(struct gn_apps *a)
{
	if (a->y == GN_FORTH_ROWS) {
		a->y--;
		a->top = (uint8_t)((a->top + 1) % GN_FORTH_ROWS);
		clear_row(a, a->y);
		a->dirty = ALL_ROWS;
	}
}

static void on_print(void *ctx, const uint8_t *text, size_t len)
{
	struct gn_apps *a = ctx;
	const uint8_t *const end = text + len;

	while (text < end) {
		uint8_t cells[GN_FORTH_COLUMNS];
		size_t n = 0;

		scroll(a);
		if (*text == '\n' || a->x == GN_FORTH_COLUMNS) {
			text += *text == '\n';
			a->x = 0;
			a->y++;
			continue;
		}
		while (text < end && *text != '\n' && a->x + n < GN_FORTH_COLUMNS) {
			cells[n++] = gn_text_cell(gn_text_next(&text, end));
		}
		put_cells(a, a->x, a->y, cells, n);
		a->x = (uint8_t)(a->x + n);
	}
}

void gn_apps_row(struct gn_apps *a, unsigned y, uint8_t *cells)
{
	uint8_t line[GN_FORTH_LINE];

	a->dirty &= ~(1u << y);
	for (unsigned x = 0; x < GN_FORTH_COLUMNS; x++) {
		if (x % GN_FORTH_LINE == 0 && !a->host.read(a->host.ctx, place(a, y) + x, line)) {
			memset(line, '?', sizeof(line));
		}
		cells[x] = line[x % GN_FORTH_LINE];
		if ((cells[x] & 0x7F) < 0x20 || cells[x] == 0x7F || cells[x] == 0xA0) {
			cells[x] = '?'; /* the chip has returned something else than was written */
		}
	}
}

/* --------------------------- the rest of its host ------------------------- */

static bool on_read(void *ctx, uint32_t addr, uint8_t *data)
{
	const struct gn_apps *a = ctx;

	return a->host.read(a->host.ctx, addr, data);
}

static bool on_write(void *ctx, uint32_t addr, const uint8_t *data)
{
	const struct gn_apps *a = ctx;

	return a->host.write(a->host.ctx, addr, data);
}

static int on_source(void *ctx)
{
	struct gn_apps *a = ctx;
	const uint32_t at = a->source_at, left = a->source_size - at;
	char path[PATH];

	if (!left) {
		return -1;
	}
	if (at % sizeof(a->source) == 0 &&
	    !a->archive->fs.read(a->archive->fs.ctx, path_to(path, here, &a->name, ".FTH"), at, a->source,
				 left < sizeof(a->source) ? left : sizeof(a->source))) {
		a->unreadable = true;
		a->source_size = at;
		return -1;
	}
	a->source_at++;
	return a->source[at % sizeof(a->source)];
}

static int32_t on_key(void *ctx, bool take)
{
	struct gn_apps *a = ctx;
	const uint32_t key = a->keys[0];

	if (!a->key_count) {
		return -1;
	}
	if (take) {
		memmove(a->keys, a->keys + 1, sizeof(a->keys) - sizeof(a->keys[0]));
		a->key_count--;
	}
	return (int32_t)key;
}

static bool on_send(void *ctx, struct gn_addr to, const uint8_t *text, size_t len)
{
	struct gn_apps *a = ctx;

	return gn_post_app_send(a->post, &a->name, to, text, len);
}

static bool on_receive(void *ctx, struct gn_addr *from, uint8_t *text, size_t *len)
{
	struct gn_apps *a = ctx;
	struct gn_letter l;

	if (!text) {
		return gn_archive_has(a->archive, &a->name);
	}
	if (!gn_archive_take(a->archive, &a->name, &l, text)) {
		return false;
	}
	a->changed = true;
	*from = l.who;
	*len = l.len;
	return true;
}

bool gn_apps_start(struct gn_apps *a, const struct gn_app_name *name)
{
	const struct gn_forth_host host = {
		.ctx = a, .read = on_read, .write = on_write, .source = on_source, .print = on_print,
		.screen = on_screen, .clear = on_clear, .key = on_key, .send = on_send, .receive = on_receive,
		.files = &a->files, .lines = gn_files_lines, .get_line = gn_files_get, .put_line = gn_files_put,
		.erase = gn_files_erase, .may_broadcast = size_of(a, here, name, ".ALL") >= 0,
	};
	const int32_t size = size_of(a, here, name, ".FTH");

	if (size < 0) {
		return false;
	}
	a->name = *name;
	a->state = GN_APPS_RUNNING;
	a->status = GN_FORTH_BUSY;
	a->unreadable = false;
	a->source_at = 0;
	a->source_size = (uint32_t)size;
	a->key_count = 0;
	memset(&a->files, 0, sizeof(a->files));
	a->files.fs = a->archive->fs;
	a->files.app = *name;
	on_clear(a);
	gn_forth_init(&a->forth, &host, MEMORY);
	return true;
}

void gn_apps_stop(struct gn_apps *a)
{
	a->state = GN_APPS_NONE;
}

void gn_apps_key(struct gn_apps *a, uint32_t key)
{
	if (a->key_count < GN_APPS_KEYS) {
		a->keys[a->key_count++] = key;
	}
}

/* -------------------------------- the list -------------------------------- */

static bool has_ending(const char *file, const char *small)
{
	const char *p = file + strcspn(file, ".");

	for (; *small; small++) {
		if ((*p++ | 0x20) != *small) { /* a point stays one */
			return false;
		}
	}
	return !*p;
}

static void on_app(void *to, const char *file)
{
	struct gn_apps *a = to;
	struct gn_app_name name;
	unsigned at = a->count;

	if (!has_ending(file, ".fth") || !gn_app_name(&name, file) || a->count == GN_APPS_LISTED) {
		return;
	}
	for (; at && memcmp(name.c, a->list[at - 1].c, GN_APP_NAME_SIZE) < 0; at--) {
		a->list[at] = a->list[at - 1];
	}
	a->list[at] = name;
	a->count++;
}

bool gn_apps_list(struct gn_apps *a, bool card)
{
	const struct gn_fs *fs = &a->archive->fs;
	char path[PATH];

	if (card != a->card) {
		a->card = a->host.card(a->host.ctx, card) && card;
	}
	a->count = 0;
	a->may_call = 0;
	if (card != a->card || !fs->list(fs->ctx, path_to(path, card ? card_path : here, NULL, ""), on_app, a)) {
		return false;
	}
	for (unsigned i = 0; !card && i < a->count; i++) {
		a->may_call |= (uint32_t)(size_of(a, here, &a->list[i], ".ALL") >= 0) << i;
	}
	return true;
}

bool gn_apps_installed(const struct gn_apps *a, const struct gn_app_name *name)
{
	return size_of(a, here, name, ".FTH") != -1; /* if in doubt, keep its messages */
}

bool gn_apps_allow(struct gn_apps *a, unsigned index, bool may_call)
{
	const struct gn_app_name *name = &a->list[index];
	char path[PATH];

	if (may_call ? !a->archive->fs.write(a->archive->fs.ctx, path_to(path, here, name, ".ALL"), 0, (const uint8_t *)"Y", 1) :
		       !remove_it(a, name, ".ALL")) {
		return false;
	}
	a->may_call = (a->may_call & ~(1u << index)) | (uint32_t)may_call << index;
	if (same(name, &a->name)) {
		a->forth.host.may_broadcast = may_call;
	}
	return true;
}

/* ---------------------------------- jobs ---------------------------------- */

static void begin(struct gn_apps *a, enum gn_apps_job job, const struct gn_app_name *name)
{
	a->job_name = *name; /* it may be in the list */
	a->job = job;
	a->job_at = 0;
	a->job_failed = false;
	if (a->state != GN_APPS_NONE && same(&a->job_name, &a->name)) {
		gn_apps_stop(a);
	}
}

void gn_apps_copy(struct gn_apps *a, const struct gn_app_name *name)
{
	const int32_t size = size_of(a, card_path, name, ".FTH");

	begin(a, GN_APPS_COPYING, name);
	a->job_size = (uint32_t)size;
	a->job_failed = size <= 0 || size > GN_APPS_SOURCE_MAX || !remove_it(a, name, ".NEW");
}

void gn_apps_delete(struct gn_apps *a, const struct gn_app_name *name)
{
	begin(a, GN_APPS_DELETING, name);
}

void gn_apps_cancel(struct gn_apps *a)
{
	if (a->job == GN_APPS_COPYING) {
		a->job = GN_APPS_IDLE;
		remove_it(a, &a->job_name, ".NEW");
	}
}

/* The next piece. The new one takes the place of the old when it is complete. */
static bool copy(struct gn_apps *a, bool *done)
{
	const struct gn_fs *fs = &a->archive->fs;
	const uint32_t left = a->job_size - a->job_at, n = left < CHUNK ? left : CHUNK;
	uint8_t data[CHUNK];
	char path[PATH], to[PATH];

	path_to(to, here, &a->job_name, ".NEW");
	if (n) {
		a->job_at += n;
		return fs->read(fs->ctx, path_to(path, card_path, &a->job_name, ".FTH"), a->job_at - n, data, n) &&
		       fs->write(fs->ctx, to, a->job_at - n, data, n);
	}
	*done = true;
	/* Whoever has been trusted with calling everybody, it was not this one. */
	return remove_it(a, &a->job_name, ".ALL") && fs->rename(fs->ctx, to, path_to(path, here, &a->job_name, ".FTH"));
}

static void on_file(void *to, const char *file)
{
	if (strlen(file) < 16) {
		strcpy(to, file);
	}
}

/* One file. The source text goes last, so until then one can delete it again. */
static bool delete(struct gn_apps *a, bool *done)
{
	const struct gn_fs *fs = &a->archive->fs;
	char path[PATH], file[17] = "/";

	if (!fs->list(fs->ctx, path_to(path, here, &a->job_name, ""), on_file, file + 1)) {
		return false;
	}
	if (file[1]) {
		return remove_it(a, &a->job_name, file);
	}
	*done = true;
	for (uint8_t box = GN_BOX_APPS; box < GN_BOX_PEOPLE; box++) {
		if (!memcmp(a->archive->box[box].key, a->job_name.c, GN_APP_NAME_SIZE) && !gn_archive_delete(a->archive, box)) {
			return false;
		}
	}
	return remove_it(a, &a->job_name, "") && remove_it(a, &a->job_name, ".NEW") &&
	       remove_it(a, &a->job_name, ".ALL") && remove_it(a, &a->job_name, ".FTH");
}

bool gn_apps_run(struct gn_apps *a, int64_t now)
{
	a->changed = false;
	if (a->job != GN_APPS_IDLE) {
		bool done = false;

		a->job_failed = a->job_failed || !(a->job == GN_APPS_COPYING ? copy : delete)(a, &done);
		if (a->job_failed || done) {
			a->job = GN_APPS_IDLE;
		}
		a->changed = true;
	}
	if (a->state == GN_APPS_RUNNING) {
		a->status = gn_forth_run(&a->forth, now, STEPS);
		if (a->status == GN_FORTH_DONE || a->status == GN_FORTH_FAILED) {
			a->state = a->status == GN_FORTH_FAILED || a->unreadable ? GN_APPS_FAILED : GN_APPS_FINISHED;
			a->changed = true;
		}
	}
	return a->changed;
}

void gn_apps_init(struct gn_apps *a, const struct gn_apps_host *host, struct gn_archive *archive, struct gn_post *post)
{
	memset(a, 0, sizeof(*a));
	a->host = *host;
	a->archive = archive;
	a->post = post;
}
