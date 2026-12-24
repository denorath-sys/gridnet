/* SPDX-License-Identifier: GPL-3.0-only */
/* Applications from the card to the screen: copied, replaced and deleted while the
 * power fails, and run, also on a RAM chip that returns wrong data. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>

#include "apps.h"
#include "text.h"
#ifdef ON_LITTLEFS
#include "littlefs/flash.h"
#define ROUNDS 1500
#define SOON 40
#else
#include "disk.h"
#define ROUNDS 6000
#define SOON 9
#endif

static uint32_t state = 1;
static struct gn_archive archive;
static struct gn_post post;
static struct gn_screen link_;
static struct gn_apps apps;
static uint8_t ram[GN_FORTH_MEMORY_MAX];
static bool bad_ram, no_card, card_is_on;
static char card[2][GN_APPS_SOURCE_MAX + 2]; /* SHOP.FTH and two that are not for us */
static int64_t now;
static const struct gn_app_name shop = {"SHOP"}, chess = {"CHESS"};

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

/* ------------------------------ flash and card ---------------------------- */

#ifdef ON_LITTLEFS
static const struct gn_fs *flash_is(void)
{
	return &flash_fs;
}
#else
static struct disk disk;
#define cut disk.cut
static const struct gn_fs *flash_is(void)
{
	static struct gn_fs fs;

	fs = disk_fs(&disk);
	return &fs;
}
#endif

static const char *on_card(const char *path)
{
	if (strncmp(path, "/SD:", 4)) {
		return NULL;
	}
	assert(card_is_on);
	return !strcmp(path, "/SD:/apps/SHOP.FTH") ? card[0] : !strcmp(path, "/SD:/apps/CHESS.FTH") ? card[1] : "";
}

static int32_t both_size(void *ctx, const char *path)
{
	const char *c = on_card(path);

	(void)ctx;
	return c ? (*c ? (int32_t)strlen(c) : -1) : flash_is()->size(flash_is()->ctx, path);
}

static bool both_read(void *ctx, const char *path, uint32_t at, uint8_t *data, size_t len)
{
	const char *c = on_card(path);

	(void)ctx;
	if (!c) {
		return flash_is()->read(flash_is()->ctx, path, at, data, len);
	}
	if (no_card || at + len > strlen(c)) {
		return false;
	}
	memcpy(data, c + at, len);
	return true;
}

static bool both_write(void *ctx, const char *path, uint32_t at, const uint8_t *data, size_t len)
{
	(void)ctx;
	assert(!strncmp(path, "/lfs/", 5));
	return flash_is()->write(flash_is()->ctx, path, at, data, len);
}

static bool both_remove(void *ctx, const char *path)
{
	(void)ctx;
	assert(!strncmp(path, "/lfs/", 5));
	return flash_is()->remove(flash_is()->ctx, path);
}

static int32_t both_count(void *ctx, const char *path)
{
	(void)ctx;
	return flash_is()->count(flash_is()->ctx, path);
}

static bool both_list(void *ctx, const char *path, void (*each)(void *to, const char *name), void *to)
{
	static const char *const files[] = {"shop.fth", "Chess.Fth", "read.me", "corner-shop.fth", "._shop.fth", ".fth", "A.FTHX", "B.C.FTH", "C"};

	(void)ctx;
	if (strncmp(path, "/SD:", 4)) {
		return flash_is()->list(flash_is()->ctx, path, each, to);
	}
	assert(card_is_on && !strcmp(path, "/SD:/apps"));
	for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		each(to, files[i]);
	}
	return !no_card;
}

static bool both_rename(void *ctx, const char *from, const char *to)
{
	(void)ctx;
	assert(!strncmp(from, "/lfs/", 5));
	return flash_is()->rename(flash_is()->ctx, from, to);
}

static const struct gn_fs both = {NULL, both_size, both_read, both_write, both_remove, both_count, both_list, both_rename};

static bool on_card_needed(void *ctx, bool on)
{
	(void)ctx;
	card_is_on = on && !no_card;
	return card_is_on || !on;
}

/* ------------------------------ everything else --------------------------- */

static bool ram_read(void *ctx, uint32_t addr, uint8_t *data)
{
	(void)ctx;
	assert(addr % GN_FORTH_LINE == 0 && addr < sizeof(ram));
	memcpy(data, ram + addr, GN_FORTH_LINE);
	if (bad_ram && !rnd(20)) {
		data[rnd(GN_FORTH_LINE)] = (uint8_t)rnd(256);
	}
	return !bad_ram || rnd(500);
}

static bool ram_write(void *ctx, uint32_t addr, const uint8_t *data)
{
	(void)ctx;
	assert(addr % GN_FORTH_LINE == 0 && addr < sizeof(ram));
	memcpy(ram + addr, data, GN_FORTH_LINE);
	return !bad_ram || rnd(500);
}

static bool installed(void *ctx, const struct gn_app_name *app)
{
	(void)ctx;
	return gn_apps_installed(&apps, app);
}

static void boot(void)
{
	const struct gn_apps_host host = {NULL, ram_read, ram_write, on_card_needed};

#ifdef ON_LITTLEFS
	flash_mount();
#endif
	cut = -1;
	card_is_on = false;
	assert(gn_archive_load(&archive, &both));
	gn_apps_init(&apps, &host, &archive, &post);
	post.archive = &archive;
	post.screen = &link_;
	post.app.waiting = false;
}

static void wipe(void)
{
#ifdef ON_LITTLEFS
	flash_clear();
#else
	disk_clear(&disk);
#endif
	boot();
}

static void run(int ms)
{
	for (; ms > 0; ms -= 10) {
		now += 10;
		gn_apps_run(&apps, now);
	}
}

static void row_is(unsigned y, const char *text)
{
	uint8_t cells[GN_FORTH_COLUMNS], want[GN_FORTH_COLUMNS];
	const uint8_t *p = (const uint8_t *)text, *const end = p + strlen(text);
	size_t n = 0;

	memset(want, ' ', sizeof(want));
	while (p < end) {
		want[n++] = gn_text_cell(gn_text_next(&p, end));
	}
	gn_apps_row(&apps, y, cells);
	if (memcmp(cells, want, sizeof(cells))) {
		printf("row %u:\n%.80s\n%.80s\n", y, (char *)cells, (char *)want);
		assert(!"the right row");
	}
}

static void install(const struct gn_app_name *name, const char *source)
{
	strcpy(card[!memcmp(name->c, chess.c, 8)], source);
	assert(gn_apps_list(&apps, true));
	gn_apps_copy(&apps, name);
	for (int i = 0; apps.job != GN_APPS_IDLE; i++) {
		assert(i < 1000);
		gn_apps_run(&apps, now);
	}
	assert(gn_apps_list(&apps, false) && !card_is_on);
}

/* --------------------------------- the tests ------------------------------ */

/* The shop from the README, a customer, and a power cut. */
static void a_shop(void)
{
	static const char *const customers[] = {"1", "3"};
	struct gn_letter l = {.who = {{1, 3, 7, 11}}, .type = GN_APP_DATA, .trust = GN_TRUST_PINNED};
	uint8_t text[GN_LETTER_MAX];

	install(&shop, ": ORDERS S\" ORDERS\" ;\r\n"
		       ": ADD ( text file -- ) DUP LINES SWAP PUT-LINE ;\r\n"
		       ": SHOW ORDERS LINES 0 DO 0 I I ORDERS GET-LINE WRITE LOOP ;\r\n"
		       ": TAKE\r\n"
		       "  GET-MSG DUP S\"  wants \" JOIN ROT JOIN ORDERS ADD\r\n"
		       "  SHOW S\" Thank you\" SWAP SEND-MSG ;\r\n"
		       ": MAIN SHOW BEGIN MSG? IF TAKE THEN 200 WAIT AGAIN ;\r\n"
		       "MAIN\r\n");
	assert(!apps.job_failed && apps.count == 1 && !memcmp(apps.list[0].c, shop.c, 8));
	for (uint32_t i = 0; i < 2; i++) {
		l.id = l.seq = i + 1;
		l.type = GN_APP_DATA;
		l.len = (uint8_t)gn_app_wrap(text, &shop, (const uint8_t *)customers[i], 1);
		assert(gn_archive_receive(&archive, &l, true, text, installed, NULL) && l.box != GN_NO_BOX);
	}
	l.len = (uint8_t)gn_app_wrap(text, &chess, (const uint8_t *)"e4", 2);
	l.id = l.seq = 9;
	assert(gn_archive_receive(&archive, &l, true, text, installed, NULL) && l.box == GN_NO_BOX); /* not installed */
	assert(gn_apps_start(&apps, &shop));
	run(2000);
	assert(apps.state == GN_APPS_RUNNING);
	row_is(0, "01.03.07.11 wants 1");
	assert(post.app.waiting && post.app.len == 8 + 9 && !memcmp(post.app.text, "SHOP\0\0\0\0Thank you", 17));
	assert(post.app.to.b[3] == 11);
	post.app.waiting = false; /* it has left */
	run(2000);
	row_is(1, "01.03.07.11 wants 3");
	assert(post.app.waiting && !gn_archive_has(&archive, &shop));
	boot();
	assert(gn_apps_start(&apps, &shop));
	run(500);
	row_is(0, "01.03.07.11 wants 1");
	row_is(1, "01.03.07.11 wants 3");
	row_is(2, "");
}

static void words(void)
{
	/* The keys, one after the other, no more than there is room for. */
	install(&chess, ": GO BEGIN KEY DUP 113 = IF DROP 5 0 / THEN EMIT AGAIN ; GO");
	assert(gn_apps_start(&apps, &chess));
	run(100);
	assert(apps.status == GN_FORTH_KEY);
	for (uint32_t i = 0; i < 20; i++) {
		gn_apps_key(&apps, 'A' + i);
	}
	run(100);
	row_is(0, "ABCDEFGH");
	gn_apps_key(&apps, 0x15F);
	run(100);
	row_is(0, "ABCDEFGHş");
	gn_apps_key(&apps, 'q');
	run(100);
	assert(apps.state == GN_APPS_FAILED && apps.forth.error == GN_FORTH_DIVISION);

	install(&chess, "0 0 S\" ╔═╗█\" WRITE 78 24 S\" wide\" WRITE");
	assert(gn_apps_start(&apps, &chess));
	run(100);
	assert(apps.state == GN_APPS_FINISHED);
	row_is(0, "+=+#");
	row_is(24, "                                                                              wi");

	/* Only if the user allows it, and not for what replaces it. */
	install(&chess, "S\" hello\" BROADCAST SEND-MSG");
	assert(gn_apps_start(&apps, &chess));
	run(100);
	assert(apps.state == GN_APPS_FAILED && apps.forth.error == GN_FORTH_NO_BROADCAST);
	assert(!memcmp(apps.list[0].c, chess.c, 8) && gn_apps_allow(&apps, 0, true));
	boot();
	assert(gn_apps_list(&apps, false) && apps.may_call == 1);
	assert(gn_apps_start(&apps, &chess));
	run(100);
	assert(apps.state == GN_APPS_FINISHED && post.app.waiting && post.app.len == 5);
	install(&chess, "S\" hello\" BROADCAST SEND-MSG ");
	assert(!apps.may_call);
	install(&chess, "( nothing )");
	assert(gn_apps_allow(&apps, 0, true) && gn_apps_allow(&apps, 0, false) && !apps.may_call);

	/* The largest, and one that is too large; none; no card. */
	static char large[GN_APPS_SOURCE_MAX + 2];

	memset(large, ' ', GN_APPS_SOURCE_MAX + 1);
	memcpy(large, "1 .", 3);
#ifdef ON_LITTLEFS
	large[GN_APPS_SOURCE_MAX - 1] = '7';
	install(&chess, large);
	assert(apps.job_failed);
	large[GN_APPS_SOURCE_MAX] = 0;
	memcpy(large + GN_APPS_SOURCE_MAX - 4, " 2 .", 4);
	install(&chess, large);
	assert(!apps.job_failed && gn_apps_start(&apps, &chess));
	for (int i = 0; i < 1000 && apps.state == GN_APPS_RUNNING; i++) {
		run(10);
	}
	assert(apps.state == GN_APPS_FINISHED);
	row_is(0, "12");
#else
	install(&chess, large);
	assert(apps.job_failed);
#endif
	install(&chess, "");
	assert(apps.job_failed);
	no_card = true;
	assert(!gn_apps_list(&apps, true) && !apps.card && gn_apps_list(&apps, false));
	no_card = false;
	strcpy(card[0], "1 .");
	assert(gn_apps_list(&apps, true) && apps.count == 2 && !memcmp(apps.list[0].c, chess.c, 8));
	gn_apps_copy(&apps, &shop);
	no_card = true; /* taken out */
	gn_apps_run(&apps, now);
	assert(apps.job == GN_APPS_IDLE && apps.job_failed);
	no_card = false;
	assert(gn_apps_list(&apps, false));
}

/* What it prints, against the simplest terminal there is. */
static void printing(void)
{
	static uint8_t all[4000][80];

	for (int round = 0; round < 60; round++) {
		char source[3000];
		size_t n = 0;
		unsigned x = 0, y = 0;

		memset(all, ' ', sizeof(all));
		while (n < 2500) {
			if (rnd(3)) {
				n += (size_t)sprintf(source + n, "CR ");
				x = 0;
				y++;
			} else {
				unsigned len = rnd(8) ? rnd(12) : rnd(200);

				n += (size_t)sprintf(source + n, ".\" ");
				while (len--) {
					const char c = (char)('a' + rnd(26));

					source[n++] = c;
					if (x == 80) {
						x = 0;
						y++;
					}
					all[y][x++] = (uint8_t)c;
				}
				n += (size_t)sprintf(source + n, "\" ");
			}
		}
		install(&chess, source);
		assert(gn_apps_start(&apps, &chess));
		run(1000);
		assert(apps.state == GN_APPS_FINISHED);
		/* A line break at the bottom scrolls when the next character comes. */
		{
			const unsigned first = y < 25 ? 0 : x ? y - 24 : y - 25;

			for (unsigned r = 0; r < 25; r++) {
				uint8_t cells[80];

				gn_apps_row(&apps, r, cells);
				assert(!memcmp(cells, all[first + r], 80));
			}
		}
	}
}

static void fill(char *text, uint32_t len)
{
	for (uint32_t i = 0; i < len; i++) {
		text[i] = (char)('a' + rnd(26));
	}
	text[len] = 0;
}

/* 0: none, 1 or 2: this one, complete. */
static int which(const char *const version[3])
{
	const int32_t size = both.size(NULL, "/lfs/apps/SHOP.FTH");
	static uint8_t data[4096];

	if (size < 0) {
		assert(size == -1);
		return 0;
	}
	assert(size <= 4096 && both.read(NULL, "/lfs/apps/SHOP.FTH", 0, data, (size_t)size));
	for (int i = 1; i < 3; i++) {
		if (strlen(version[i]) == (size_t)size && !memcmp(version[i], data, (size_t)size)) {
			return i;
		}
	}
	assert(!"one of the two");
	return 0;
}

static void on_any(void *to, const char *name)
{
	(void)name;
	++*(unsigned *)to;
}

static void power_cuts(void)
{
	static char a[2100], b[2100];
	const char *version[3] = {"", a, b};
	unsigned cuts = 0;
	int old = 0;

	wipe();
	for (int round = 0; round < ROUNDS; round++) {
		const bool copying = !old || rnd(3);
		const int next = copying ? 3 - (old ? old : 1) : 0;
		struct gn_files files = {.fs = both, .app = shop};
		uint8_t text[256];
		size_t len;
		int is;

		if (copying) {
			fill(next == 1 ? a : b, 1 + rnd(2000));
			strcpy(card[0], version[next]);
		}
		if (old && gn_files_lines(&files, &chess) == 0) {
			assert(gn_files_put(&files, &chess, 0, (const uint8_t *)"kept", 4));
			assert(gn_files_put(&files, &shop, 0, (const uint8_t *)"kept", 4));
		}
		assert(gn_apps_list(&apps, copying));
		if (rnd(2)) {
			cut = 1 + (long)rnd(SOON);
		}
		(copying ? gn_apps_copy : gn_apps_delete)(&apps, &shop);
		for (int i = 0; apps.job != GN_APPS_IDLE; i++) {
			assert(i < 1000);
			gn_apps_run(&apps, now);
		}
		if (cut) {
			assert(!apps.job_failed);
			cut = -1;
			is = which(version);
			assert(is == next);
			assert(both.size(NULL, "/lfs/apps/SHOP.NEW") == -1);
		} else {
			cuts++;
			boot();
			is = which(version);
			assert(is == next || is == old);
			if (!copying && is) { /* one does it again */
				gn_apps_delete(&apps, &shop);
				while (apps.job != GN_APPS_IDLE) {
					gn_apps_run(&apps, now);
				}
				assert(!apps.job_failed);
				is = which(version);
				assert(!is);
			}
		}
		files.known.c[0] = 0;
		if (copying && old) {
			assert(gn_files_get(&files, &chess, 0, text, &len) && len == 4);
		} else if (!is && !copying) {
			unsigned left = 0;

			assert(both.list(NULL, "/lfs/apps", on_any, &left) && both.list(NULL, "/lfs/apps/SHOP", on_any, &left) && !left);
		}
		old = is;
	}
	printf("%u power cuts\n", cuts);
}

#ifndef ON_LITTLEFS
/* Nothing outside of the memory is touched, and what is shown can be shown. */
static void wrong_data(void)
{
	wipe();
	install(&chess, "VARIABLE A : X PAGE 40 0 DO I 7 * 60 MOD I 25 MOD S\" abcdefghijklmn\" WRITE I . I 65 + EMIT CR LOOP "
			"A @ 1 + A ! A @ . ; : GO BEGIN X 5 WAIT AGAIN ; GO");
	bad_ram = true;
	for (int round = 0; round < 3000; round++) {
		uint8_t cells[80];

		if (apps.state != GN_APPS_RUNNING) {
			assert(gn_apps_start(&apps, &chess));
		}
		run(50);
		gn_apps_row(&apps, rnd(25), cells);
		for (int i = 0; i < 80; i++) {
			assert((cells[i] >= 0x20 && cells[i] < 0x7F) || cells[i] > 0xA0);
		}
	}
	bad_ram = false;
}
#endif

int main(int argc, char **argv)
{
	if (argc > 1) {
		state = (uint32_t)atoi(argv[1]);
	}
	setbuf(stdout, NULL);
	wipe();
	a_shop();
	words();
	printing();
	power_cuts();
#ifndef ON_LITTLEFS
	wrong_data();
	disk_clear(&disk);
#endif
	printf("stress_apps: ok\n");
	return 0;
}
