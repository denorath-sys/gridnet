/* SPDX-License-Identifier: GPL-3.0-only */
/* The screens, on a display in memory, with a stand-in for the ESP32-C3 that speaks
 * its side of the wire. First somebody uses them with a purpose, then a monkey does.
 * After every key the display must show what it would if drawn anew. The real driver draws
 * the same on a stand-in for the RA8875, whose dots are compared at first, as that is slow.
 *
 *     stress_ui shots <directory>     writes the screens for show_screens.py */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk.h"
#include "ra8875.h"
#include "text.h"
#include "ui.h"

#ifndef MONKEYS /* fewer for the emulator */
#define MONKEYS 25000
#endif
#ifndef __riscv
#define PANEL_MONKEYS 200
#endif
#define CLOCK 1798093800u /* Thu 24 Dec 2026 06:30 */

static uint32_t state = 1;
static int64_t now;
static struct disk disk;
static struct gn_archive archive;
static struct gn_contacts contacts;
static struct gn_post post;
static struct gn_screen link_;
static struct gn_ui ui;
static struct gn_apps apps;
static uint8_t ram[GN_FORTH_MEMORY_MAX];
static bool no_card;
static bool monkeys;
static uint32_t clock_offset;

static struct {
	uint8_t cell[GN_UI_HEIGHT][GN_UI_WIDTH];
	uint8_t look[GN_UI_HEIGHT][GN_UI_WIDTH];
	unsigned x, y;
	bool day;
	unsigned level;
	unsigned long drawn;
} display;

static struct gn_display driver;
static bool panel_on; /* the driver draws too */

/* ------------------------------ the ESP32-C3 ------------------------------ */

static struct {
	struct gn_addr address;
	uint8_t news, step, peer_iface;
	uint32_t id, seq;
	unsigned mails, outcomes, conflicts, found;
	struct {
		uint32_t id, seq;
		struct gn_addr src;
		uint8_t type, trust, known, hours, len, text[GN_LETTER_MAX];
	} mail[64];
	uint32_t outcome[64];
	bool deaf; /* it hangs */
	bool given_up;
	struct gn_line line;
} esp;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

static const struct gn_addr ayse = {{1, 3, 7, 15}}, mehmet = {{1, 3, 7, 21}}, shop = {{1, 3, 7, 99}},
			    unknown = {{1, 3, 8, 4}}, all = {{255, 255, 255, 255}};

static void push(void *ctx, const uint8_t *data, size_t len)
{
	(void)ctx;
	while (len--) {
		gn_screen_push(&link_, *data++, now);
	}
}

static uint8_t *put32(uint8_t *p, uint32_t v)
{
	for (int i = 3; i >= 0; i--) {
		*p++ = (uint8_t)(v >> 8 * i);
	}
	return p;
}

static uint8_t *print_of(uint8_t *p, unsigned seed)
{
	for (unsigned i = 0; i < 6; i++) {
		const unsigned n = (seed * 7919 + i * 3571) % 10000;

		*p++ = (uint8_t)(n >> 8);
		*p++ = (uint8_t)n;
	}
	return p;
}

/* What the frame from the screen side gets for an answer. */
static void radio_answers(const uint8_t *f, size_t len)
{
	static const int8_t strength[] = {-44, -63, -71, -84};
	uint8_t a[GN_WIRE_MAX + 2] = {f[0] | GN_ANSWER, f[1], GN_OK}, *p = a + 3;
	const struct gn_addr none = {{0}};

	if (!memcmp(esp.address.b, none.b, 4) && f[0] != GN_HELLO && f[0] != GN_STATUS && f[0] != GN_SET_ADDRESS) {
		a[2] = GN_NO_ADDRESS;
		gn_wire_send(a, 3, push, NULL);
		return;
	}
	switch (f[0]) {
	case GN_HELLO:
		*p++ = GN_WIRE_VERSION;
		esp.news = GN_NEWS_MAIL | GN_NEWS_OUTCOME | GN_NEWS_STATUS | (esp.conflicts ? GN_NEWS_CONFLICT : 0);
		break;
	case GN_STATUS:
		memcpy(p, esp.address.b, 4);
		p += 4;
		memcpy(p, (const uint8_t[]){0, 0, 2, 6, 2, 1, 0, 0, 1}, 9);
		p += 9;
		esp.news &= (uint8_t)~GN_NEWS_STATUS;
		break;
	case GN_NEXT:
		if (!esp.mails) {
			a[2] = GN_NONE;
			esp.news &= (uint8_t)~GN_NEWS_MAIL;
			break;
		}
		p = put32(p, esp.mail[0].id);
		memcpy(p, esp.mail[0].src.b, 4);
		p = put32(p + 4, esp.mail[0].seq);
		*p++ = esp.mail[0].type;
		*p++ = esp.mail[0].trust;
		*p++ = esp.mail[0].known;
		*p++ = 0;
		*p++ = esp.mail[0].hours;
		memcpy(p, esp.mail[0].text, esp.mail[0].len);
		p += esp.mail[0].len;
		break;
	case GN_REMOVE:
		if (esp.mails) {
			memmove(esp.mail, esp.mail + 1, --esp.mails * sizeof(esp.mail[0]));
		}
		break;
	case GN_SEND:
		assert(len >= 12);
		if (esp.outcomes == 32) {
			a[2] = GN_FULL;
			break;
		}
		p = put32(p, ++esp.seq);
		if (monkeys || f[9] != 21) { /* Mehmet is away */
			esp.outcome[esp.outcomes++] = esp.seq;
			esp.news |= GN_NEWS_OUTCOME;
		}
		break;
	case GN_OUTCOME:
		if (!esp.outcomes) {
			a[2] = GN_NONE;
			esp.news &= (uint8_t)~GN_NEWS_OUTCOME;
			break;
		}
		p = put32(p, esp.outcome[0]);
		*p++ = !esp.given_up;
		break;
	case GN_TOLD:
		if (esp.outcomes) {
			memmove(esp.outcome, esp.outcome + 1, --esp.outcomes * sizeof(esp.outcome[0]));
		}
		break;
	case GN_PEER:
		*p++ = f[5] == 4 ? 0 : 2;
		*p++ = 1;
		*p++ = 1;
		*p++ = esp.conflicts && f[5] == 15;
		if (f[5] != 4) {
			p = print_of(p, f[5]);
		}
		break;
	case GN_CONFLICT:
		if (f[2] >= esp.conflicts) {
			a[2] = GN_NONE;
			esp.news &= (uint8_t)~GN_NEWS_CONFLICT;
			break;
		}
		memcpy(p, f[2] + 1u == esp.conflicts ? esp.address.b : ayse.b, 4); /* the last is our own */
		p = print_of(p + 4, f[2] + 1u == esp.conflicts ? 12 : 15);
		p = print_of(p, 77);
		memset(p, 9, 32);
		p += 32;
		break;
	case GN_ACCEPT:
		esp.conflicts -= esp.conflicts > 0;
		break;
	case GN_SET_ADDRESS:
		memcpy(esp.address.b, f + 2, 4);
		break;
	case GN_PAIR_SEEK:
		esp.step = GN_PAIR_SEEKING;
		esp.found = 0;
		break;
	case GN_PAIR_CHOOSE:
		esp.step = GN_PAIR_CODE;
		esp.news |= GN_NEWS_PAIRING;
		break;
	case GN_PAIR_ENTER:
		assert(len == 6);
		esp.step = memcmp(f + 2, "2461", 4) ? GN_PAIR_WRONG : GN_PAIR_DONE;
		esp.news |= GN_NEWS_PAIRING;
		break;
	case GN_PAIR_STOP:
		esp.step = GN_PAIR_IDLE;
		break;
	case GN_PAIR_STATE:
		*p++ = esp.step;
		for (uint8_t i = 0; i < esp.found; i++) {
			memset(p, i + 1, 8);
			p[8] = i == 1;
			p[9] = (uint8_t)strength[i];
			p += 10;
		}
		esp.news &= (uint8_t)~GN_NEWS_PAIRING;
		break;
	case GN_CALL_ALL:
		break;
	default:
		assert(false);
	}
	gn_wire_send(a, a[2] ? 3 : (size_t)(p - a), push, NULL);
}

static uint8_t asked[GN_WIRE_MAX + 3];
static size_t asked_len;

static void screen_writes(void *ctx, const uint8_t *data, size_t len)
{
	(void)ctx;
	while (len--) {
		const size_t got = gn_line_push(&esp.line, *data++);

		if (got && !esp.deaf) {
			memcpy(asked, esp.line.buf, got);
			asked_len = got;
		}
	}
}

static void arrives(struct gn_addr from, uint8_t type, uint8_t trust, bool known, uint8_t hours, const char *text)
{
	const unsigned i = esp.mails;

	if (i == 64) {
		return;
	}
	esp.mail[i].id = ++esp.id;
	esp.mail[i].seq = esp.id;
	esp.mail[i].src = from;
	esp.mail[i].type = type;
	esp.mail[i].trust = trust;
	esp.mail[i].known = known;
	esp.mail[i].hours = hours;
	esp.mail[i].len = (uint8_t)strlen(text);
	memcpy(esp.mail[i].text, text, strlen(text));
	esp.mails++;
	esp.news |= GN_NEWS_MAIL;
}

/* ------------------------------ the main side ----------------------------- */

static uint32_t on_time(void *ctx)
{
	(void)ctx;
	return clock_offset ? clock_offset + (uint32_t)(now / 1000) : 0;
}

static bool on_set_time(void *ctx, uint32_t time)
{
	(void)ctx;
	clock_offset = time - (uint32_t)(now / 1000);
	return true;
}

static bool sees(const char *text);

static void on_draw(void *ctx, unsigned x, unsigned y, enum gn_look look, const uint8_t *cells, size_t len)
{
	(void)ctx;
	assert(y < GN_UI_HEIGHT && x < GN_UI_WIDTH && len && len <= GN_UI_WIDTH - x);
	for (size_t i = 0; i < len; i++) {
		assert((cells[i] >= 0x20 && cells[i] < 0x7F) || cells[i] > 0xA0);
		display.cell[y][x + i] = cells[i];
		display.look[y][x + i] = (uint8_t)(look + (display.day ? 4 : 0));
	}
	display.drawn += len;
	if (panel_on) {
		gn_display_draw(&driver, x, y, look, cells, len);
	}
}

static void on_light(void *ctx, bool day, unsigned level)
{
	(void)ctx;
	assert(level >= 1 && level <= GN_LIGHT_LEVELS);
	display.day = day;
	display.level = level;
	if (panel_on) {
		gn_display_light(&driver, day, level);
	}
}

static void on_cursor(void *ctx, unsigned x, unsigned y)
{
	(void)ctx;
	assert(x <= GN_UI_WIDTH && y < GN_UI_HEIGHT);
	display.x = x;
	display.y = y;
	if (panel_on) {
		gn_display_cursor(&driver, x, y);
	}
}

static bool installed(void *ctx, const struct gn_app_name *app)
{
	(void)ctx;
	return gn_apps_installed(&apps, app);
}

static bool ram_read(void *ctx, uint32_t addr, uint8_t *data)
{
	(void)ctx;
	memcpy(data, ram + addr, GN_FORTH_LINE);
	return true;
}

static bool ram_write(void *ctx, uint32_t addr, const uint8_t *data)
{
	(void)ctx;
	memcpy(ram + addr, data, GN_FORTH_LINE);
	return true;
}

static bool on_card(void *ctx, bool on)
{
	(void)ctx;
	return !on || !no_card;
}

static void on_reply(void *ctx, const struct gn_reply *r)
{
	(void)ctx;
	if (!gn_post_reply(&post, r, now)) {
		gn_ui_reply(&ui, r);
	}
}

static void on_news(void *ctx, uint8_t news)
{
	(void)ctx;
	gn_post_news(&post, news);
	gn_ui_news(&ui, news);
}

static void on_live(void *ctx, struct gn_addr src, uint8_t type, enum gn_trust trust, const uint8_t *text, size_t len)
{
	(void)ctx;
	gn_post_live(&post, src, type, trust, text, len);
}

static void on_silent(void *ctx, bool silent)
{
	(void)ctx;
	gn_ui_silent(&ui, silent);
}

static void on_mismatch(void *ctx, uint8_t version)
{
	(void)ctx, (void)version;
	assert(false);
}

static void on_changed(void *ctx, uint8_t box)
{
	(void)ctx, (void)box;
	gn_ui_changed(&ui);
}

static void on_trouble(void *ctx, bool trouble)
{
	(void)ctx;
	gn_ui_trouble(&ui, trouble);
}

static void boot(void)
{
	const struct gn_screen_callbacks cb = {NULL, screen_writes, on_reply, on_news, on_live, on_silent, on_mismatch};
	const struct gn_post_callbacks post_cb = {NULL, on_time, installed, on_changed, on_trouble};
	const struct gn_ui_host host = {NULL, on_draw, on_cursor, on_time, on_set_time, on_light};
	const struct gn_apps_host apps_host = {NULL, ram_read, ram_write, on_card};
	const struct gn_fs fs = disk_fs(&disk);

	disk.cut = -1;
	asked_len = 0;
	assert(gn_archive_load(&archive, &fs) && gn_contacts_load(&contacts, &fs));
	gn_screen_init(&link_, &cb, now);
	gn_post_init(&post, &archive, &link_, &post_cb);
	gn_apps_init(&apps, &apps_host, &archive, &post);
	gn_ui_init(&ui, &host, &archive, &post, &contacts, &apps);
}

static void run(int ms)
{
	for (int i = 0; i < ms; i += 10) {
		now += 10;
		for (int k = 0; k < 4; k++) {
			if (asked_len) {
				const size_t len = asked_len;

				asked_len = 0;
				radio_answers(asked, len);
			}
			gn_screen_run(&link_, now);
			gn_ui_run(&ui, now);
			gn_post_run(&post, now);
		}
		if (now % 1000 == 0 && esp.news && !esp.deaf) {
			uint8_t news[3 + 2] = {GN_NEWS, 0, esp.news};

			gn_wire_send(news, 3, push, NULL);
		}
	}
	gn_ui_run(&ui, now);
}

/* The dots are those of the cells. */
static void panel_shows_it(void)
{
	for (unsigned y = 0; panel_on && y < 480; y++) {
		for (unsigned x = 0; x < 800; x++) {
			const unsigned column = x / GN_CELL_WIDTH, row = (y - 2) / GN_CELL_HEIGHT;
			const bool inside = y >= 2 && row < GN_UI_HEIGHT;

			assert(panel.dot[y][x] == panel_expects(&gn_ui_palette[display.day], inside ? display.cell[row][column] : ' ',
				inside ? display.look[row][column] & 3 : 0, x % GN_CELL_WIDTH, (y - 2) % GN_CELL_HEIGHT,
				inside && display.x == column && display.y == row));
		}
	}
	assert(!panel_on || panel_brightness() == display.level);
}

/* Nothing on the display is out of date. */
static void up_to_date(void)
{
	static __typeof__(display) before;
	static unsigned looked;

	if (disk.broken) {
		return; /* then writes that are said to have failed may show */
	}
	if (apps.job != GN_APPS_IDLE || (apps.state == GN_APPS_RUNNING && apps.status == GN_FORTH_BUSY)) {
		return; /* drawing it anew would let it go on */
	}
	if (++looked % 10 == 0) {
		panel_shows_it();
	}
	before = display;
	memset(display.cell, 0, sizeof(display.cell));
	gn_ui_redraw(&ui);
	gn_ui_run(&ui, now);
	gn_ui_run(&ui, now); /* reading marks as read */
	for (unsigned y = 0; y < GN_UI_HEIGHT; y++) {
		if (memcmp(display.cell[y], before.cell[y], GN_UI_WIDTH) || memcmp(display.look[y], before.look[y], GN_UI_WIDTH)) {
			printf("row %u was:\n%.80s\nand is:\n%.80s\n", y, (char *)before.cell[y], (char *)display.cell[y]);
			assert(false);
		}
	}
	assert(display.x == GN_UI_WIDTH || !sees("Enter open"));
	assert(before.x == display.x && (before.x == GN_UI_WIDTH || before.y == display.y));
}

static void press(uint32_t key)
{
	gn_ui_key(&ui, key);
	gn_ui_run(&ui, now);
	up_to_date();
	run(20);
	up_to_date();
}

static void write_text(const char *text)
{
	const uint8_t *p = (const uint8_t *)text, *const end = p + strlen(text);

	while (p < end) {
		press(gn_text_next(&p, end));
	}
}

static bool sees(const char *text)
{
	uint8_t cells[GN_UI_WIDTH];
	const uint8_t *p = (const uint8_t *)text, *const end = p + strlen(text);
	size_t len = 0;

	while (p < end) {
		cells[len++] = gn_text_cell(gn_text_next(&p, end));
	}
	for (unsigned y = 0; y < GN_UI_HEIGHT; y++) {
		for (unsigned x = 0; x + len <= GN_UI_WIDTH; x++) {
			if (!memcmp(display.cell[y] + x, cells, len)) {
				return true;
			}
		}
	}
	return false;
}

#define MUST_SEE(text) (sees(text) ? (void)0 : missing(text, __LINE__))
static void missing(const char *text, int at)
{
	printf("line %d: \"%s\" is not on the screen:\n", at, text);
	for (unsigned y = 0; y < GN_UI_HEIGHT; y++) {
		printf("|%.80s|\n", (char *)display.cell[y]);
	}
	assert(!"on the screen");
}

static const char *shots;

static void shot(const char *name)
{
	char path[300];
	FILE *f;

	if (!shots) {
		return;
	}
	snprintf(path, sizeof(path), "%s/%s.screen", shots, name);
	f = fopen(path, "wb");
	assert(f);
	panel_shows_it();
	fwrite(panel.dot, 1, sizeof(panel.dot), f);
	fclose(f);
}

/* -------------------------------- with sense ------------------------------ */

static void add_person(const char *address, const char *name)
{
	press('a');
	write_text(address);
	press(GN_KEY_ENTER);
	write_text(name);
	press(GN_KEY_ENTER);
	MUST_SEE(name);
	press(GN_KEY_ESCAPE);
}

static void first_start(void)
{
	run(2000);
	MUST_SEE("Welcome.");
	press(GN_KEY_ESCAPE);
	MUST_SEE("Welcome."); /* there is no way around it */
	write_text("01.03.07.200");
	press(GN_KEY_ENTER);
	MUST_SEE("from 1 to 127");
	press(GN_KEY_BACKSPACE);
	press(GN_KEY_BACKSPACE);
	press(GN_KEY_BACKSPACE);
	write_text("12");
	shot("1-welcome");
	press(GN_KEY_ENTER);
	run(2000);
	MUST_SEE("GRIDNET  01.03.07.12");
	MUST_SEE("5028 8599 2170 5741 9312 2883");
	press('T');
	write_text("2026-12-24 06:3x");
	press(GN_KEY_ENTER);
	MUST_SEE("Like this");
	press(GN_KEY_BACKSPACE);
	write_text("0");
	press(GN_KEY_ENTER);
	MUST_SEE("Thu 24 Dec  06:30");
	shot("8-this-terminal");
	press(GN_KEY_ESCAPE);
	MUST_SEE("Press N to write to somebody");
}

static void people(void)
{
	press('p');
	add_person("1.3.7.99", "Bakkal Şükrü");
	add_person("01.03.07.15", "Ayşe");
	add_person("01.03.07.21", "Mehmet");
	add_person("01.03.07.33", "Çiğdem");
	add_person("01.03.07.34", "İrem");
	add_person("01.03.07.35", "Ilgın");
	add_person("01.03.07.36", "Ömer");
	add_person("01.03.07.37", "Cem");
	{
		static const char *const sorted[] = {"Ayşe", "Bakkal Şükrü", "Cem", "Çiğdem", "Ilgın", "İrem", "Mehmet", "Ömer"};
		uint8_t name[GN_NAME_MAX];

		assert(contacts.count == 8);
		for (unsigned i = 0; i < 8; i++) {
			const size_t len = gn_contacts_name(&contacts, gn_contacts_get(&contacts, i), name);

			assert(len == strlen(sorted[i]) && !memcmp(name, sorted[i], len));
		}
	}
	for (int i = 0; i < 9; i++) {
		press(GN_KEY_UP);
	}
	shot("4-people");
	press(0x131); /* the key I of a Turkish keyboard */
	run(100);
	MUST_SEE("by radio");
	shot("5-person");
	press('n'); /* another name */
	press(GN_KEY_ESCAPE);
	press(GN_KEY_ESCAPE);
	press(GN_KEY_DOWN);
	press(GN_KEY_DOWN);
	press('d');
	MUST_SEE("Y or N");
	press('y');
	assert(contacts.count == 7 && !sees("Cem"));
	press(GN_KEY_ESCAPE);
}

static void talking(void)
{
	arrives(ayse, GN_MSG, GN_TRUST_PINNED, true, 14, "Are you at home tomorrow evening?");
	arrives(all, GN_MSG, GN_TRUST_PINNED, true, 14, "x");
	esp.mails--;
	arrives(shop, GN_MSG, GN_TRUST_PINNED, true, 9, "Bread is ready, shall I keep two for you?");
	arrives(unknown, GN_MSG, GN_TRUST_FIRST_CONTACT, false, 3, "Hello, I am new in number 8. Is anybody there?");
	arrives(mehmet, GN_BROADCAST, GN_TRUST_PINNED, true, 1, "The water will be off from 9 to 11 this morning.");
	run(3000);
	MUST_SEE("4 NEW");
	press('n');
	write_text("çi");
	MUST_SEE("Çiğdem  01.03.07.33");
	press(GN_KEY_ESCAPE);
	press('N');
	write_text("ayse");
	MUST_SEE("nobody");
	press(GN_KEY_ENTER);
	MUST_SEE("There is nobody of that name");
	press(GN_KEY_BACKSPACE);
	press(GN_KEY_BACKSPACE);
	press(GN_KEY_ENTER);
	MUST_SEE("Are you at home tomorrow evening?");
	write_text("Yes, from seven on. Shall I bring something?");
	press(GN_KEY_ENTER);
	run(3000);
	MUST_SEE("arrived");
	arrives(ayse, GN_MSG, GN_TRUST_PINNED, true, 0,
		"Çok iyi! Just yourself. Mehmet comes too, and we want to look at the lamp on the stairs, "
		"which has been dark since last week. If you still have that ladder, that would help.");
	run(2000);
	MUST_SEE("Çok iyi! Just yourself. Mehmet comes too, and we");
	write_text("I do. Görüşürüz");
	press(GN_KEY_LEFT);
	press(GN_KEY_BACKSPACE);
	press(0xFC);
	press('y');
	press(GN_KEY_BACKSPACE);
	MUST_SEE("I do. Görüşürüz");
	press(GN_KEY_RIGHT);
	shot("3-conversation");
	/* What is not sent stays while one looks at something else. */
	press(GN_KEY_TAB);
	MUST_SEE("01.03.07.15");
	press(GN_KEY_ESCAPE);
	MUST_SEE("I do. Görüşürüz");
	press(GN_KEY_ENTER);
	run(3000);
	press(GN_KEY_ESCAPE);
	press('n');
	write_text("01.03.07.12");
	press(GN_KEY_ENTER);
	MUST_SEE("That is your own address");
	press(GN_KEY_ESCAPE);
	press('n');
	write_text("Meh");
	press(GN_KEY_ENTER);
	write_text("Are you there?");
	press(GN_KEY_ENTER);
	run(3000);
	MUST_SEE("sent");
	press(GN_KEY_ESCAPE);
	press('e');
	for (int i = 0; i < 140; i++) {
		press('x');
	}
	MUST_SEE("134/134");
	MUST_SEE("No longer than this");
	for (int i = 0; i < 134; i++) {
		press(GN_KEY_BACKSPACE);
	}
	press(GN_KEY_ENTER); /* nothing */
	press(GN_KEY_ESCAPE);
	shot("2-messages");
	/* The stranger's: up, down, open, read, delete. */
	press(GN_KEY_DOWN);
	press(GN_KEY_DOWN);
	press(GN_KEY_DOWN);
	press(GN_KEY_UP);
	press(GN_KEY_DOWN);
	press(GN_KEY_ENTER);
	MUST_SEE("stranger");
	MUST_SEE("new key");
	press(GN_KEY_ESCAPE);
	press('d');
	press('n');
	MUST_SEE("I am new in number 8");
	press('d');
	press('y');
	assert(!sees("I am new in number 8"));
}

static void pairing(void)
{
	press('t');
	press('p');
	run(100);
	MUST_SEE("Unplug the Adapter");
	esp.found = 4;
	esp.news |= GN_NEWS_PAIRING;
	run(2000);
	MUST_SEE("in use by somebody");
	shot("6-pairing");
	press(GN_KEY_DOWN);
	press(GN_KEY_ENTER);
	MUST_SEE("May they go on?");
	press('y');
	run(2000);
	MUST_SEE("blue light flashes");
	write_text("1234");
	shot("7-code");
	press(GN_KEY_ENTER);
	run(2000);
	MUST_SEE("That was not the code");
	press(GN_KEY_ENTER);
	press('n');
	run(2000);
	write_text("2467");
	press(GN_KEY_ENTER);
	MUST_SEE("Four digits from 1 to 6");
	press(GN_KEY_BACKSPACE);
	write_text("1");
	press(GN_KEY_ENTER);
	run(2000);
	MUST_SEE("Done.");
	press(GN_KEY_ESCAPE);
	press(GN_KEY_ESCAPE);
}

static void conflicts(void)
{
	esp.conflicts = 2;
	esp.news |= GN_NEWS_CONFLICT;
	run(2000);
	MUST_SEE("Press K");
	press('k');
	MUST_SEE("Key so far");
	shot("9-conflict");
	press('n');
	MUST_SEE("Somebody else uses your address");
	press(GN_KEY_ESCAPE);
	press('k');
	press('y');
	MUST_SEE("Somebody else uses your address"); /* the one that is left */
	esp.conflicts = 0;
	press('n');
	assert(!sees("Press K"));
}

static void light(void)
{
	assert(!display.day && display.level == 3);
	press('L');
	assert(display.day && display.level == 5);
	press('+'); /* there is no more */
	assert(display.level == 5);
	press('-');
	assert(display.level == 4);
	shot("10-day-messages");
	press('n');
	write_text("l+-");
	MUST_SEE("l+-");
	assert(display.day && display.level == 4);
	press(GN_KEY_BRIGHTER); /* these work while one types, and leave it alone */
	press(GN_KEY_LIGHT);
	MUST_SEE("l+-");
	assert(!display.day && display.level == 3);
	press(GN_KEY_ESCAPE);
	for (int i = 0; i < 9; i++) {
		press('-');
	}
	assert(display.level == 1);
	press('t');
	run(100);
	MUST_SEE("night, brightness 1");
	press('+');
	MUST_SEE("night, brightness 2");
	press('l');
	MUST_SEE("day, brightness 5");
	press(GN_KEY_ESCAPE);
	press('n');
	write_text("ayse");
	press(GN_KEY_BACKSPACE);
	press(GN_KEY_BACKSPACE);
	press(GN_KEY_ENTER);
	shot("11-day-conversation");
	press(GN_KEY_ESCAPE);
	boot(); /* and it is remembered */
	run(1000);
	assert(display.day && display.level == 5);
	press('l');
	assert(display.level == 2);
	disk.broken = true;
	press('+');
	press('+');
	disk.broken = false;
	assert(display.level == 4);
	press('-');
	/* Nonsense in the file: as if there were none. */
	assert(disk_fs(&disk).write(&disk, "/lfs/light", 0, (const uint8_t[]){7, 0, 9}, 3));
	boot();
	assert(!display.day && display.level == 3);
	run(1000);
	up_to_date();
}

/* The card is a part of the disk. */
static void put_on_card(const char *name, const char *source)
{
	char path[32];

	snprintf(path, sizeof(path), "/SD:/apps/%s", name);
	assert(disk_write(&disk, path, 0, (const uint8_t *)source, strlen(source)));
}

static void applications(void)
{
	put_on_card("SHOP.FTH",
		    ": TITLE\n"
		    "  30 1 S\" ╔══════════════════╗\" WRITE\n"
		    "  30 2 S\" ║ CORNER SHOP      ║\" WRITE\n"
		    "  30 3 S\" ╚══════════════════╝\" WRITE ;\n"
		    ": ORDERS S\" ORDERS\" ;\n"
		    ": ADD DUP LINES SWAP PUT-LINE ;\n"
		    ": SHOW ORDERS LINES 0 DO 4 I 6 + I ORDERS GET-LINE WRITE LOOP ;\n"
		    ": TAKE GET-MSG DUP S\"  wants \" JOIN ROT JOIN ORDERS ADD\n"
		    "  SHOW S\" Thank you\" SWAP SEND-MSG ;\n"
		    ": MAIN PAGE TITLE SHOW BEGIN MSG? IF TAKE THEN 200 WAIT AGAIN ;\n"
		    "MAIN\n");
	put_on_card("ECHO.FTH", ": GO BEGIN KEY EMIT AGAIN ; GO");
	put_on_card("BROKEN.FTH", "1 .\n2 .\nTYPO");
	put_on_card("ALL.FTH", "S\" hello\" BROADCAST SEND-MSG");
	put_on_card("LOOP.FTH", ": GO BEGIN 42 . AGAIN ; GO");
	press('a');
	MUST_SEE("None yet. Press C");
	no_card = true;
	press('c');
	MUST_SEE("There is no card");
	no_card = false;
	press('c');
	MUST_SEE("Applications on the card");
	for (int i = 0; i < 5; i++) {
		if (i) {
			press('c');
		}
		for (int k = 0; k < i; k++) {
			press(GN_KEY_DOWN);
		}
		press(GN_KEY_ENTER);
		run(200);
		assert(!apps.card && apps.count == i + 1);
	}
	press('c');
	press(GN_KEY_ENTER);
	MUST_SEE("Replace it?");
	press('n');
	press(GN_KEY_ESCAPE);
	MUST_SEE("SHOP");
	for (int i = 0; i < 4; i++) {
		press(GN_KEY_DOWN);
	}
	press(GN_KEY_ENTER);
	run(100);
	MUST_SEE("CORNER SHOP");
	assert(!sees("GRIDNET"));
	arrives(ayse, GN_APP_DATA, GN_TRUST_PINNED, true, 0, "SHOPxxxx2 bread");
	memset(esp.mail[esp.mails - 1].text + 4, 0, 4);
	run(3000);
	MUST_SEE("01.03.07.15 wants 2 bread");
	press('l'); /* a key like any other */
	assert(!display.day);
	press(GN_KEY_LIGHT); /* this one is not */
	assert(display.day);
	MUST_SEE("01.03.07.15 wants 2 bread");
	press(GN_KEY_LIGHT);
	shot("13-application");
	press(GN_KEY_ESCAPE);
	MUST_SEE("running");
	press(GN_KEY_ESCAPE);
	MUST_SEE("SHOP is running");
	/* It goes on behind the others. */
	arrives(mehmet, GN_APP_DATA, GN_TRUST_PINNED, true, 0, "SHOPxxxxmilk");
	memset(esp.mail[esp.mails - 1].text + 4, 0, 4);
	arrives(shop, GN_APP_DATA, GN_TRUST_PINNED, true, 0, "ECHOxxxxe4");
	memset(esp.mail[esp.mails - 1].text + 4, 0, 4);
	run(3000);
	press('a');
	MUST_SEE("1 NEW"); /* for the one that is not running */
	press(GN_KEY_DOWN);
	press(GN_KEY_DOWN);
	press(GN_KEY_DOWN);
	press(GN_KEY_DOWN);
	press(GN_KEY_ENTER);
	MUST_SEE("01.03.07.21 wants milk");
	press(GN_KEY_ESCAPE);
	/* Another one. */
	press(GN_KEY_UP);
	press(GN_KEY_UP);
	press(GN_KEY_ENTER);
	MUST_SEE("only one can");
	press('n');
	MUST_SEE("running");
	press(GN_KEY_ENTER);
	press('y');
	write_text("Merhaba ş");
	run(100);
	MUST_SEE("Merhaba ş");
	assert(!sees("CORNER"));
	press(GN_KEY_ESCAPE);
	press('s');
	assert(!sees("running"));
	/* Those that stop by themselves. */
	press(GN_KEY_UP);
	press(GN_KEY_ENTER);
	run(100);
	MUST_SEE("BROKEN stopped: unknown word TYPO, line 3   Esc back");
	MUST_SEE("12");
	press('x');
	press(GN_KEY_ESCAPE);
	MUST_SEE("stopped: unknown word TYPO, line 3");
	press(GN_KEY_UP);
	press(GN_KEY_ENTER);
	run(100);
	MUST_SEE("may not broadcast");
	press(GN_KEY_ESCAPE);
	press('b');
	MUST_SEE("calls all");
	press(GN_KEY_ENTER);
	run(3000);
	MUST_SEE("ALL finished   Esc back");
	press(GN_KEY_ESCAPE);
	/* One that never waits cannot keep the user from anything. */
	for (int i = 0; i < 3; i++) {
		press(GN_KEY_DOWN);
	}
	press(GN_KEY_ENTER);
	run(3000);
	MUST_SEE("424242");
	press(GN_KEY_ESCAPE);
	press('s');
	press(GN_KEY_DOWN);
	press(GN_KEY_ENTER);
	run(100);
	press(GN_KEY_ESCAPE);
	shot("12-applications");
	press('d');
	MUST_SEE("Delete it, with all that it has stored?");
	press('y');
	run(100);
	assert(apps.count == 4 && apps.state == GN_APPS_NONE && !sees("SHOP"));
	press(GN_KEY_ESCAPE);
}

static void many(void)
{
	char text[40];

	for (unsigned i = 0; i < 60; i++) {
		snprintf(text, sizeof(text), "message number %u", i);
		arrives((struct gn_addr){{2, 1, 1, (uint8_t)(i + 1)}}, GN_MSG, GN_TRUST_PINNED, true, 0, text);
	}
	run(8000);
	MUST_SEE("message number 59");
	press(GN_KEY_UP);
	for (int i = 0; i < 17; i++) {
		press(GN_KEY_DOWN);
	}
	assert(!sees("message number 59"));
	for (int i = 0; i < 80; i++) {
		press(GN_KEY_DOWN);
	}
	MUST_SEE("Bread is ready");
	esp.deaf = true;
	press('t'); /* asks for something */
	run(5000);
	MUST_SEE("RADIO DOES NOT ANSWER");
	esp.deaf = false;
	run(2000);
	MUST_SEE("RADIO 6");
	press(GN_KEY_ESCAPE);
	disk.broken = true;
	arrives(ayse, GN_MSG, GN_TRUST_PINNED, true, 0, "still there?");
	run(3000);
	MUST_SEE("The memory does not take anything");
	disk.broken = false;
	run(65000);
	assert(!sees("The memory does not"));
	for (int i = 0; i < 100; i++) {
		press(GN_KEY_UP);
	}
	MUST_SEE("still there?");
}

/* -------------------------------- without it ------------------------------ */

static void monkey(unsigned rounds)
{
	static const uint32_t keys[] = {GN_KEY_BACKSPACE, GN_KEY_TAB, GN_KEY_ENTER, GN_KEY_ENTER, GN_KEY_ENTER, GN_KEY_ESCAPE,
					GN_KEY_ESCAPE, GN_KEY_UP, GN_KEY_DOWN, GN_KEY_LEFT, GN_KEY_RIGHT, 'n', 'e', 'p', 't',
					'd', 'y', 'a', 'i', 'w', 'r', 'k', 'a', 'c', 's', 'b', 'l', '+', '-', GN_KEY_LIGHT, GN_KEY_DARKER, GN_KEY_BRIGHTER, 0xF707, 0, 0xFFFFFFFF, 0x1F600, 0x20AC, 0x11F};
	static const char *const words[] = {"01.03.07.15", "2.1.1.7", "2461", "1234", "May", "2027-02-28 23:59", "9.9.9.9",
					    "a text with some words in it, and a veryveryveryveryveryveryveryveryverylongone"};

	monkeys = true;
	for (unsigned i = 0; i < rounds; i++) {
		if (rnd(6) == 0) {
			write_text(words[rnd(sizeof(words) / sizeof(words[0]))]);
		} else {
			press(rnd(4) ? keys[rnd(sizeof(keys) / sizeof(keys[0]))] : 0x20 + rnd(0x160));
		}
		if (rnd(20) == 0) {
			char text[GN_LETTER_MAX + 1] = {0};
			const unsigned len = rnd(GN_LETTER_MAX);

			for (unsigned k = 0; k < len; k++) {
				text[k] = (char)(rnd(3) ? 'a' + rnd(26) : rnd(4) ? ' ' : 1 + rnd(255));
			}
			arrives((struct gn_addr){{2, 1, (uint8_t)rnd(3), (uint8_t)(1 + rnd(120))}},
				rnd(5) ? GN_MSG : GN_BROADCAST, (uint8_t)(1 + rnd(4)), rnd(2), (uint8_t)rnd(200), text);
		}
		if (rnd(30) == 0) {
			no_card = rnd(4) == 0;
			esp.found = rnd(5);
			esp.step = (uint8_t)rnd(9);
			esp.news |= GN_NEWS_PAIRING;
		}
		if (rnd(60) == 0) {
			esp.conflicts = rnd(3);
			esp.news |= GN_NEWS_CONFLICT;
		}
		esp.deaf = esp.deaf ? rnd(10) : rnd(300) == 0;
		esp.given_up = rnd(2);
		if (disk.broken && !rnd(10)) {
			disk.broken = false;
			gn_ui_redraw(&ui); /* what could not be marked as read can be now */
			gn_ui_run(&ui, now);
		} else if (rnd(300) == 0) {
			disk.broken = true;
		}
		if (rnd(200) == 0) {
			uint8_t restarted[3 + 2] = {GN_NEWS, 0, GN_NEWS_RESTARTED};

			esp.step = 0;
			gn_wire_send(restarted, 3, push, NULL);
		}
		if (rnd(300) == 0) {
			disk.broken = false;
			boot();
		}
		if (rnd(3) == 0) {
			run((int)rnd(3000));
			up_to_date();
		}
	}
	esp.deaf = disk.broken = false;
	run(70000);
	assert(!esp.mails && !archive.unsent);
}

static void texts(void)
{
	for (uint32_t c = 0; c < 0x110000; c++) {
		uint8_t bytes[4];
		const size_t len = gn_text_put(bytes, c);
		const uint8_t *p = bytes;

		if (c < 0xD800 || c >= 0xE000) {
			assert(gn_text_next(&p, bytes + len) == c && p == bytes + len);
		}
		assert(c > 0x300 || ((gn_text_cell(c) >= 0x20 && gn_text_cell(c) < 0x7F) || gn_text_cell(c) > 0xA0));
	}
	for (int i = 0; i < 100000; i++) { /* anything at all: it always gets to the end */
		uint8_t bytes[8];
		const uint8_t *p = bytes;

		for (int k = 0; k < 8; k++) {
			bytes[k] = (uint8_t)rnd(256);
		}
		while (p < bytes + 8) {
			const uint8_t *const q = p;

			gn_text_next(&p, bytes + 8);
			assert(p > q && p <= bytes + 8);
		}
	}
	for (uint32_t t = CLOCK / 60 * 60; t < 4000000000u; t += 86400 * 3 + 3660) {
		const struct gn_date d = gn_text_date(t);
		const unsigned v[5] = {d.year, d.month, d.day, d.hour, d.minute};
		uint8_t text[16];

		for (int i = 0, at = 0; i < 5; i++) {
			for (int digit = i ? 10 : 1000; digit; digit /= 10) {
				text[at++] = (uint8_t)('0' + v[i] / (unsigned)digit % 10);
			}
			if (i < 4) {
				text[at++] = (uint8_t)"-- :"[i];
			}
		}
		assert(gn_text_to_time(text, 16) == (d.year < 2100 ? t : 0));
	}
	assert(gn_text_to_time((const uint8_t *)"2027-02-29 00:00", 16) == 0);
	assert(gn_text_to_time((const uint8_t *)"2028-02-29 00:00", 16) != 0);
	assert(gn_text_date(CLOCK).weekday == 3 && gn_text_date(CLOCK).hour == 6 && gn_text_date(CLOCK).minute == 30);
}

int main(int argc, char **argv)
{
#ifdef __riscv
	(void)argc, (void)argv;
#else
	if (argc > 2 && !strcmp(argv[1], "shots")) {
		shots = argv[2];
	} else if (argc > 1) {
		state = (uint32_t)atoi(argv[1]);
	}
#endif
#ifndef __riscv
	setbuf(stdout, NULL);
#endif
	texts();
	disk_clear(&disk);
#ifdef PANEL_MONKEYS
	panel_on = true;
	assert(gn_display_init(&driver, &panel_host));
#endif
	boot();
	first_start();
	people();
	talking();
	pairing();
	conflicts();
	light();
	applications();
	many();
	if (!shots) {
#ifdef PANEL_MONKEYS
		monkey(PANEL_MONKEYS);
		panel_on = false;
#endif
		monkey(MONKEYS);
	}
	disk_clear(&disk);
	printf("stress_ui: ok, %lu characters drawn\n", display.drawn);
	return 0;
}
