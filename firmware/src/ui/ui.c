/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui.h"
#include "text.h"

#include <string.h>

enum view { HOME, TALK, PEOPLE, PERSON, SELF, PAIR, CONFLICT, APPS, APP, WIRELESS };

enum { BAR = 1, BODY = 2, INPUT = 4, FOOT = 8, ALL = 15 };

enum typing {
	NOTHING,
	LETTER,
	TO,
	NAME,
	ADDRESS,
	OWN_ADDRESS,
	TIME,
	CODE,
	/* These are answered with one key. */
	DELETE_BOX,
	DELETE_PERSON,
	KEEP_OTHERS,
	DELETE_APP,
	REPLACE_APP,
	OTHER_APP,
	FORGET_KEYS,
};

/* What to ask the ESP32-C3, in this order. */
enum {
	STOP = 1, SEEK = 2, CHOOSE = 4, ENTER = 8, SET_ADDRESS = 16, ACCEPT = 32, RIVAL = 64, PEER = 128, STATE = 256,
	KEYS_STOP = 512, KEYS_FORGET = 1024, KEYS_SEEK = 2048, KEYS_CHOOSE = 4096, KEYS_STATE = 8192,
};

/* Rows. */
enum { TITLE = 1, LIST = 3, LIST_ROWS = 17, PROMPT = 21, TYPED = 22, NOTICE = 23, KEYS = 24 };
/* In a conversation. */
enum { TALK_TOP = 2, TALK_END = 19, RULE = 19, TALK_TYPED = 20, TYPED_WIDTH = 78 };
enum { TIME_AT = 1, WHO_AT = 7, TEXT_AT = 19, TEXT_WIDTH = 50, STATE_AT = 71 };

static const struct gn_addr everybody = {{255, 255, 255, 255}}, nobody = {{0}};
/* Amber on black; black on white, which the sun leaves readable for longest. */
const struct gn_palette gn_ui_palette[2] = {{0x00, {0xF4, 0xAC, 0xF9}}, {0xFF, {0x00, 0x49, 0x02}}};

static const char light_path[] = "/lfs/light";
static const char *const loudness[GN_LOUDEST + 1] = {"off", "quiet", "medium", "loud"};
static const char try_later[] = "That did not work. Please try again.";

static bool same(struct gn_addr a, struct gn_addr b)
{
	return !memcmp(a.b, b.b, GN_ADDR_SIZE);
}

/* --------------------------------- drawing -------------------------------- */

/* Characters into the row, from x to before `end`. Returns where they end. */
static unsigned put(struct gn_ui *u, unsigned x, unsigned end, const uint8_t *text, size_t len)
{
	const uint8_t *const text_end = text + len;

	while (x < end && text < text_end) {
		u->row[x++] = gn_text_cell(gn_text_next(&text, text_end));
	}
	return x;
}

static unsigned puts_at(struct gn_ui *u, unsigned x, const char *text)
{
	return put(u, x, GN_UI_WIDTH, (const uint8_t *)text, strlen(text));
}

static unsigned put_number(struct gn_ui *u, unsigned x, unsigned n, unsigned digits)
{
	char text[11];
	unsigned i = sizeof(text) - 1;

	text[i] = 0;
	do {
		text[--i] = (char)('0' + n % 10);
		n /= 10;
	} while (i && (n || sizeof(text) - 1 - i < digits));
	return puts_at(u, x, text + i);
}

static unsigned put_address(struct gn_ui *u, unsigned x, struct gn_addr addr)
{
	char text[16];

	gn_text_address(text, addr);
	return puts_at(u, x, text);
}

/* The name, or the address if there is none. */
static unsigned put_who(struct gn_ui *u, unsigned x, unsigned end, struct gn_addr addr)
{
	uint8_t name[GN_NAME_MAX];
	const size_t len = gn_contacts_name(u->contacts, addr, name);
	char text[16];

	return len ? put(u, x, end, name, len) : put(u, x, end, (const uint8_t *)text, gn_text_address(text, addr));
}

/* Show the row from x to before `end`, and empty that part of it. */
static void show(struct gn_ui *u, unsigned y, unsigned x, unsigned end, enum gn_look look)
{
	u->host.draw(u->host.ctx, x, y, look, u->row + x, end - x);
	memset(u->row + x, ' ', end - x);
}

static void line(struct gn_ui *u, unsigned y, enum gn_look look)
{
	show(u, y, 0, GN_UI_WIDTH, look);
}

static void say(struct gn_ui *u, unsigned y, enum gn_look look, const char *text)
{
	puts_at(u, 1, text);
	line(u, y, look);
}

/* "Thu 24 Dec", or "24 Dec" without the weekday. */
static unsigned put_day(struct gn_ui *u, unsigned x, struct gn_date d, bool weekday)
{
	static const char days[] = "MonTueWedThuFriSatSun", months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";

	if (weekday) {
		x = put(u, x, GN_UI_WIDTH, (const uint8_t *)days + 3 * d.weekday, 3) + 1;
	}
	x = put_number(u, x, d.day, 2) + 1;
	return put(u, x, GN_UI_WIDTH, (const uint8_t *)months + 3 * (d.month - 1), 3);
}

static unsigned put_hour(struct gn_ui *u, unsigned x, struct gn_date d)
{
	x = put_number(u, x, d.hour, 2);
	x = puts_at(u, x, ":");
	return put_number(u, x, d.minute, 2);
}

static uint32_t now_is(struct gn_ui *u)
{
	return u->host.time(u->host.ctx);
}

static void draw_bar(struct gn_ui *u)
{
	const struct gn_status *s = &u->post->status;
	const uint32_t time = now_is(u);
	unsigned x = puts_at(u, 1, "GRIDNET") + 2, unread = 0;

	x = u->post->has_status && !same(s->address, nobody) ? put_address(u, x, s->address) + 3 : x;
	if (u->silent) {
		puts_at(u, x, "RADIO DOES NOT ANSWER");
	} else if (u->post->has_status) {
		const bool linked = s->iface[2].state == 2 && s->iface[2].neighbours;

		/* With an Adapter the radio to the others rests. That is no fault, so it is not mentioned. */
		if (s->iface[1].state == 2) {
			x = put_number(u, puts_at(u, x, "RADIO "), s->iface[1].neighbours, 1) + 3;
		} else if (!linked) {
			x = puts_at(u, x, "RADIO OFF") + 3;
		}
		if (s->adapters) {
			puts_at(u, x, linked ? "ADAPTER OK" : "ADAPTER OFF");
		}
	}
	for (unsigned i = 0; i < GN_BOXES; i++) {
		unread += i < GN_BOX_APPS || i >= GN_BOX_PEOPLE ? u->archive->box[i].unread : 0;
	}
	if (unread) {
		puts_at(u, put_number(u, 52, unread, 1), " NEW");
	}
	if (u->battery <= GN_LOW_BATTERY && !u->cable) {
		puts_at(u, put_number(u, puts_at(u, 62, "BATTERY "), u->battery, 1), "%");
	} else if (time) {
		put_day(u, 62, gn_text_date(time), true);
	}
	if (time) {
		put_hour(u, 74, gn_text_date(time));
	}
	line(u, 0, GN_LOOK_INVERSE);
}

/* ------------------------------ conversations ----------------------------- */

/* The one that is chosen, or the newest if that is gone. */
static uint8_t chosen_box(struct gn_ui *u)
{
	const uint8_t newest = gn_archive_box(u->archive, UINT32_MAX);

	if (u->box < GN_BOX_APPS || (u->box >= GN_BOX_PEOPLE && u->box < GN_BOXES)) {
		if (u->archive->box[u->box].count) {
			return u->box;
		}
	}
	return newest;
}

static void put_box_name(struct gn_ui *u, unsigned x, unsigned end, uint8_t box)
{
	static const char *const calls[] = {"Everybody", "Calls by strangers"};
	struct gn_addr addr;

	if (box < GN_BOX_APPS) {
		put(u, x, end, (const uint8_t *)calls[box], strlen(calls[box]));
		return;
	}
	memcpy(addr.b, u->archive->box[box].key, GN_ADDR_SIZE);
	put_who(u, x, end, addr);
}

static void draw_box(struct gn_ui *u, unsigned y, uint8_t box, bool chosen)
{
	const struct gn_box *b = &u->archive->box[box];
	uint8_t text[GN_LETTER_MAX];
	struct gn_letter l;

	put_box_name(u, 1, 22, box);
	if (b->unread) {
		put_number(u, 23, b->unread, 1);
	}
	if (gn_archive_letter(u->archive, box, 0, &l, text)) {
		if (l.time) {
			const struct gn_date d = gn_text_date(l.time);

			if (l.time / 86400 == now_is(u) / 86400) {
				put_hour(u, 28, d);
			} else {
				put_day(u, 27, d, false);
			}
		}
		put(u, l.state == GN_LETTER_RECEIVED ? 35 : puts_at(u, 35, "You: "), GN_UI_WIDTH - 1, text, l.len);
	}
	line(u, y, chosen ? GN_LOOK_INVERSE : b->unread ? GN_LOOK_BRIGHT : GN_LOOK_NORMAL);
}

static size_t app_len(const struct gn_app_name *name)
{
	size_t len = 0;

	while (len < GN_APP_NAME_SIZE && name->c[len]) {
		len++;
	}
	return len;
}

static void draw_home(struct gn_ui *u)
{
	const uint8_t chosen = chosen_box(u);
	unsigned index = 0, first, y = LIST;
	uint8_t box = gn_archive_box(u->archive, UINT32_MAX);

	if (u->apps->state == GN_APPS_RUNNING) {
		puts_at(u, put(u, 62, GN_UI_WIDTH, u->apps->name.c, app_len(&u->apps->name)), " is running");
	}
	say(u, TITLE, GN_LOOK_BRIGHT, "Messages");
	line(u, 2, GN_LOOK_NORMAL);
	if (box == GN_NO_BOX) {
		say(u, y++, GN_LOOK_NORMAL, "Nothing here yet. Press N to write to somebody.");
	}
	for (uint8_t b = box; b != chosen; b = gn_archive_box(u->archive, u->archive->box[b].last)) {
		index++;
	}
	first = index - index % LIST_ROWS;
	for (unsigned i = 0; box != GN_NO_BOX && i < first + LIST_ROWS; i++) {
		if (i >= first) {
			draw_box(u, y++, box, box == chosen);
		}
		box = gn_archive_box(u->archive, u->archive->box[box].last);
	}
	while (y < PROMPT) {
		line(u, y++, GN_LOOK_NORMAL);
	}
}

static uint8_t talk_box(const struct gn_ui *u)
{
	return u->strangers ? GN_BOX_STRANGE_CALLS : gn_archive_find(u->archive, u->who);
}

/* Where the line that begins at `from` ends, and where the next begins. */
static size_t wrap(const uint8_t *text, size_t len, size_t from, unsigned width, size_t *next)
{
	const uint8_t *p = text + from, *const end = text + len;
	size_t space = 0;

	for (unsigned x = 0; p < end; x++) {
		const size_t at = (size_t)(p - text);

		if (*p == ' ') {
			space = at;
		}
		if (x == width) {
			*next = space > from ? space + 1 : at;
			return space > from ? space : at;
		}
		gn_text_next(&p, end);
	}
	*next = len;
	return len;
}

static const char *state_of(const struct gn_letter *l)
{
	switch (l->state) {
	case GN_LETTER_RECEIVED:
		return l->trust == GN_TRUST_PINNED ? "" : l->trust == GN_TRUST_FIRST_CONTACT ? "new key" : "unproven";
	case GN_LETTER_UNSENT:
		return "waiting";
	case GN_LETTER_SENT:
		return "sent";
	case GN_LETTER_DELIVERED:
		return l->type == GN_BROADCAST ? "sent" : "arrived";
	default:
		return "failed";
	}
}

/* Its last lines, so that they end before row `y`. Returns the row of the first. */
static unsigned draw_letter(struct gn_ui *u, unsigned y, const struct gn_letter *l, const uint8_t *text)
{
	const bool ours = l->state != GN_LETTER_RECEIVED;
	size_t from[16], end[16], next = 0;
	unsigned lines = 0;

	do { /* two lines together are longer than one is wide, so 10 are enough */
		from[lines] = next;
		end[lines] = wrap(text, l->len, next, TEXT_WIDTH, &next);
		lines++;
	} while (next < l->len && lines < 16);
	while (lines-- && y > TALK_TOP) {
		y--;
		if (!lines) {
			if (l->time) {
				put_hour(u, TIME_AT, gn_text_date(l->time));
			}
			if (ours) {
				puts_at(u, WHO_AT, "You");
			} else {
				put_who(u, WHO_AT, TEXT_AT - 1, l->who);
			}
			puts_at(u, STATE_AT, state_of(l));
		}
		put(u, TEXT_AT, STATE_AT, text + from[lines], end[lines] - from[lines]);
		show(u, y, 0, TEXT_AT, GN_LOOK_DIM);
		show(u, y, TEXT_AT, STATE_AT, ours ? GN_LOOK_DIM : GN_LOOK_NORMAL);
		show(u, y, STATE_AT, GN_UI_WIDTH, l->state > GN_LETTER_DELIVERED ? GN_LOOK_BRIGHT : GN_LOOK_DIM);
	}
	return y;
}

static void draw_talk(struct gn_ui *u)
{
	const uint8_t box = talk_box(u);
	uint8_t text[GN_LETTER_MAX];
	struct gn_letter l;
	uint32_t day = 0;
	unsigned y = TALK_END;

	if (box != GN_NO_BOX && box < GN_BOX_APPS) {
		put_box_name(u, 1, 40, box);
	} else if (same(u->who, everybody)) {
		puts_at(u, 1, "Everybody");
	} else {
		const unsigned x = put_who(u, 1, 40, u->who);

		if (gn_contacts_name(u->contacts, u->who, text)) {
			put_address(u, x + 2, u->who);
		}
		if (box == GN_NO_BOX || u->archive->box[box].stranger) {
			puts_at(u, STATE_AT, "stranger");
		}
	}
	line(u, TITLE, GN_LOOK_BRIGHT);
	for (unsigned back = u->back; y > TALK_TOP; back++) {
		const bool there = box != GN_NO_BOX && gn_archive_letter(u->archive, box, back, &l, text);

		/* Above the first of a day, its date. */
		if (day && (!there || l.time / 86400 != day)) {
			put_day(u, TEXT_AT, gn_text_date(day * 86400), true);
			line(u, --y, GN_LOOK_DIM);
		}
		if (!there) {
			break;
		}
		day = l.time / 86400;
		y = draw_letter(u, y, &l, text);
	}
	while (y > TALK_TOP) {
		line(u, --y, GN_LOOK_NORMAL);
	}
	if (!u->back && !u->away && box != GN_NO_BOX && u->archive->box[box].unread) {
		gn_archive_mark_read(u->archive, box);
		u->draw |= BAR;
	}
}

/* ------------------------------ other screens ----------------------------- */

static void draw_people(struct gn_ui *u)
{
	const unsigned count = u->contacts->count, first = u->person - u->person % LIST_ROWS;

	say(u, TITLE, GN_LOOK_BRIGHT, "People");
	line(u, 2, GN_LOOK_NORMAL);
	for (unsigned i = 0; i < PROMPT - LIST; i++) {
		if (!count && !i) {
			puts_at(u, 1, "Nobody here yet. Press A to add somebody.");
		}
		if (i < LIST_ROWS && first + i < count) {
			const struct gn_addr addr = gn_contacts_get(u->contacts, first + i);

			put_who(u, 1, 30, addr);
			put_address(u, 32, addr);
		}
		line(u, LIST + i, first + i == u->person && count ? GN_LOOK_INVERSE : GN_LOOK_NORMAL);
	}
}

static void put_print(struct gn_ui *u, unsigned x, const uint8_t print[GN_FINGERPRINT_SIZE])
{
	for (int i = 0; i < GN_FINGERPRINT_SIZE; i += 2) {
		x = put_number(u, x, (unsigned)print[i] << 8 | print[i + 1], 4) + 1;
	}
}

/* From row LIST on: a label and what puts itself behind it, then the rest empty. */
enum { VALUE = 14 };

static void labelled(struct gn_ui *u, unsigned y, const char *label)
{
	puts_at(u, 1, label);
	show(u, y, 0, VALUE, GN_LOOK_DIM);
	show(u, y, VALUE, GN_UI_WIDTH, GN_LOOK_NORMAL);
}

static void empty(struct gn_ui *u, unsigned y)
{
	while (y < PROMPT) {
		line(u, y++, GN_LOOK_NORMAL);
	}
}

static void draw_print(struct gn_ui *u, unsigned y)
{
	if (!u->has_peer) {
		puts_at(u, VALUE, "...");
	} else if (u->peer_known) {
		put_print(u, VALUE, u->print);
	} else {
		puts_at(u, VALUE, "not heard yet");
	}
	labelled(u, y, "Key");
}

static void draw_person(struct gn_ui *u)
{
	static const char *const ways[] = {"over the powerline", "by radio", "through your Adapter"};
	unsigned y = LIST;

	put_who(u, 1, 40, u->who);
	line(u, TITLE, GN_LOOK_BRIGHT);
	line(u, 2, GN_LOOK_NORMAL);
	put_address(u, VALUE, u->who);
	labelled(u, y++, "Address");
	puts_at(u, VALUE, !u->has_peer ? "..." : !u->cost ? "no way there is known now" : u->iface < 3 ? ways[u->iface] : "");
	labelled(u, y++, "Reached");
	draw_print(u, y++);
	line(u, y++, GN_LOOK_NORMAL);
	if (u->has_peer && u->peer_conflict) {
		say(u, y++, GN_LOOK_BRIGHT, "Somebody else claims this address. Press K on the first screen.");
	} else if (u->has_peer && u->peer_known) {
		say(u, y++, GN_LOOK_NORMAL, "On the other Terminal, T shows its key. When you meet, compare the numbers:");
		say(u, y++, GN_LOOK_NORMAL, "if they are the same, nobody can read or change what you write each other.");
	}
	empty(u, y);
}

static void draw_self(struct gn_ui *u)
{
	const struct gn_status *s = &u->post->status;
	const uint32_t time = now_is(u);
	unsigned y = LIST;

	say(u, TITLE, GN_LOOK_BRIGHT, "This Terminal");
	line(u, 2, GN_LOOK_NORMAL);
	if (u->post->has_status && same(s->address, nobody)) {
		say(u, y++, GN_LOOK_NORMAL, "Welcome. To take part you need an address of four numbers:");
		say(u, y++, GN_LOOK_NORMAL, "city, district, building and unit. Neighbours should agree on the first three.");
		say(u, y++, GN_LOOK_NORMAL, "The unit, from 1 to 127, is yours alone.");
		empty(u, y);
		return;
	}
	put_address(u, VALUE, s->address);
	labelled(u, y++, "Address");
	draw_print(u, y++);
	if (time) {
		put_hour(u, put_day(u, VALUE, gn_text_date(time), true) + 2, gn_text_date(time));
	} else {
		puts_at(u, VALUE, "not set");
	}
	labelled(u, y++, "Clock");
	if (s->iface[1].state == 2) {
		puts_at(u, put_number(u, VALUE, s->iface[1].neighbours, 1), " in earshot");
	} else {
		puts_at(u, VALUE, "off, the Adapter does the work");
	}
	labelled(u, y++, "Radio");
	puts_at(u, VALUE, !s->adapters ? "none, press P to pair with one" :
			  s->iface[2].state == 2 && s->iface[2].neighbours ? "connected" : "not in reach");
	labelled(u, y++, "Adapter");
	put_number(u, VALUE, u->archive->unsent + (unsigned)s->waiting, 1);
	labelled(u, y++, "On the way");
	put_number(u, puts_at(u, VALUE, u->light[0] ? "day, brightness " : "night, brightness "), u->light[1 + u->light[0]], 1);
	labelled(u, y++, "Display");
	puts_at(u, VALUE, loudness[u->light[3]]);
	labelled(u, y++, "Sound");
	if (u->battery <= 100) {
		puts_at(u, put_number(u, VALUE, u->battery, 1), u->cable ? "%, the cable is in" : "%");
	} else {
		puts_at(u, VALUE, "none");
	}
	labelled(u, y++, "Battery");
	empty(u, y);
}

static void draw_found(struct gn_ui *u, const char *what)
{
	for (unsigned i = 0; i < u->found_count; i++) {
		const int s = u->found[i].strength;
		const unsigned bars = s > -50 ? 5 : s > -60 ? 4 : s > -70 ? 3 : s > -80 ? 2 : 1;

		puts_at(u, put_number(u, puts_at(u, 1, what), i + 1, 1) + 2, &"*****"[5 - bars]);
		if (u->view == PAIR) {
			puts_at(u, 20, u->found[i].owned ? "in use by somebody" : "new");
		}
		line(u, LIST + 3 + i, i == u->chosen ? GN_LOOK_INVERSE : GN_LOOK_NORMAL);
	}
	empty(u, LIST + 3u + u->found_count);
}

static void draw_wireless(struct gn_ui *u)
{
	static const char *const steps[][2] = {
		[GN_KEYS_NONE] = {"There is none. It is not needed, but may be nicer to type on. Press S to look", "for one."},
		[GN_KEYS_AWAY] = {"There is one, but it is not connected. Press any of its keys.", ""},
		[GN_KEYS_HERE] = {"It is connected. Its letters are those of a Turkish Q keyboard.", ""},
		[GN_KEYS_SEEKING] = {"Let the keyboard look for a computer; its manual says how. It appears here,",
				     "the nearest first. Choose it. If it does not, it has no Bluetooth LE."},
		[GN_KEYS_ASKING] = {"Asking it ...", ""},
		[GN_KEYS_CODE] = {"Type this on the other keyboard, and then Enter there:", ""},
		[GN_KEYS_REFUSED] = {"No answer, or not that code, or it does not take one. Then others could read",
				     "what is typed, so it cannot be used. Press S to try again."},
		[GN_KEYS_UNSUITABLE] = {"This is no keyboard that the Terminal understands. Press S to look again.", ""},
		[GN_KEYS_UNSTORED] = {"That could not be stored. Press S to try again.", ""},
	};
	const unsigned step = u->step < sizeof(steps) / sizeof(steps[0]) ? u->step : 0;

	say(u, TITLE, GN_LOOK_BRIGHT, "Bluetooth keyboard");
	line(u, 2, GN_LOOK_NORMAL);
	say(u, LIST, GN_LOOK_NORMAL, steps[step][0]);
	say(u, LIST + 1, GN_LOOK_NORMAL, steps[step][1]);
	line(u, LIST + 2, GN_LOOK_NORMAL);
	draw_found(u, "Keyboard ");
	if (step == GN_KEYS_CODE) {
		put_number(u, 1, u->code, 6);
		line(u, LIST + 3, GN_LOOK_BRIGHT);
	}
}

static void draw_pair(struct gn_ui *u)
{
	static const char *const steps[][2] = {
		[GN_PAIR_IDLE] = {"One moment ...", ""},
		[GN_PAIR_SEEKING] = {"Unplug the Adapter, wait until its green light is out, and plug it in again.",
				     "It appears here within a minute, the nearest first. Choose it."},
		[GN_PAIR_ASKING] = {"Asking it to show its code ...", ""},
		[GN_PAIR_CODE] = {"Its blue light flashes four digits from 1 to 6, over and over, with a longer",
				  "pause before the first. If it does not flash, it is not yours: press Esc."},
		[GN_PAIR_CHECKING] = {"Checking ...", ""},
		[GN_PAIR_DONE] = {"Done. The Adapter now works for this Terminal.", ""},
		[GN_PAIR_WRONG] = {"That was not the code. Choose it again, and it shows a new one.", ""},
		[GN_PAIR_SILENT] = {"It does not answer. Is it still plugged in? Choose again.", ""},
		[GN_PAIR_UNSTORED] = {"It has agreed, but this could not be stored here. Choose it again.", ""},
	};
	const unsigned step = u->step < sizeof(steps) / sizeof(steps[0]) ? u->step : 0;
	const bool list = step == GN_PAIR_SEEKING || step >= GN_PAIR_WRONG;

	say(u, TITLE, GN_LOOK_BRIGHT, "Pair with an Adapter");
	line(u, 2, GN_LOOK_NORMAL);
	say(u, LIST, GN_LOOK_NORMAL, steps[step][0]);
	say(u, LIST + 1, GN_LOOK_NORMAL, steps[step][1]);
	line(u, LIST + 2, GN_LOOK_NORMAL);
	if (list) {
		draw_found(u, "Adapter ");
	} else {
		empty(u, LIST + 3);
	}
}

static void draw_conflict(struct gn_ui *u)
{
	unsigned y = LIST;

	say(u, TITLE, GN_LOOK_BRIGHT, "Two with the same address");
	line(u, 2, GN_LOOK_NORMAL);
	if (u->want & RIVAL || same(u->rival, nobody)) {
		say(u, y++, GN_LOOK_NORMAL, "...");
	} else {
		const bool ours = same(u->rival, u->post->status.address);

		put_address(u, VALUE, u->rival);
		labelled(u, y++, "Address");
		if (!ours) {
			put_who(u, VALUE, GN_UI_WIDTH, u->rival);
			labelled(u, y++, "Name");
		}
		put_print(u, VALUE, u->print);
		labelled(u, y++, ours ? "Your key" : "Key so far");
		put_print(u, VALUE, u->offered);
		labelled(u, y++, "Other key");
		line(u, y++, GN_LOOK_NORMAL);
		if (ours) {
			say(u, y++, GN_LOOK_NORMAL, "Somebody else uses your address. One of you has to take another one:");
			say(u, y++, GN_LOOK_NORMAL, "talk to them, or press A to change yours.");
		} else {
			say(u, y++, GN_LOOK_NORMAL, "Either they have a new Terminal, or somebody else pretends to be them.");
			say(u, y++, GN_LOOK_NORMAL, "Ask them in person which key theirs shows. Only if it is the other one,");
			say(u, y++, GN_LOOK_NORMAL, "press Y. Until then what comes with the other key is refused.");
		}
	}
	empty(u, y);
}

/* ------------------------------ applications ------------------------------ */

/* What has become of the one that was started last. */
static unsigned put_state(struct gn_ui *u, unsigned x)
{
	const struct gn_apps *a = u->apps;

	if (a->state != GN_APPS_FAILED) {
		return puts_at(u, x, a->state == GN_APPS_RUNNING ? "running" : "finished");
	}
	x = puts_at(u, x, "stopped: ");
	if (a->unreadable) {
		return puts_at(u, x, "its file cannot be read");
	}
	x = puts_at(u, x, gn_forth_error_text(a->forth.error));
	if (a->forth.error == GN_FORTH_UNKNOWN_WORD) {
		x = put(u, x + 1, GN_UI_WIDTH - 11, (const uint8_t *)a->forth.token, strlen(a->forth.token));
	}
	return put_number(u, puts_at(u, x, ", line "), a->forth.line, 1);
}

static void draw_apps(struct gn_ui *u)
{
	const struct gn_apps *a = u->apps;
	const unsigned first = u->app - u->app % LIST_ROWS;

	if (a->job == GN_APPS_COPYING) {
		put_number(u, puts_at(u, 40, "copying, bytes left: "), a->job_size - a->job_at, 1);
	} else if (a->job == GN_APPS_DELETING) {
		puts_at(u, 40, "deleting ...");
	}
	say(u, TITLE, GN_LOOK_BRIGHT, a->card ? "Applications on the card" : "Applications");
	line(u, 2, GN_LOOK_NORMAL);
	for (unsigned i = 0; i < PROMPT - LIST; i++) {
		const unsigned index = first + i;

		if (!a->count && !i) {
			puts_at(u, 1, a->card ? "None. They belong into the directory apps, as names like SHOP.FTH." :
						"None yet. Press C to copy one from the microSD card.");
		}
		if (i < LIST_ROWS && index < a->count) {
			const struct gn_app_name *name = &a->list[index];
			unsigned waiting = 0;

			put(u, 1, 10, name->c, app_len(name));
			for (unsigned box = GN_BOX_APPS; !a->card && box < GN_BOX_PEOPLE; box++) {
				waiting += memcmp(u->archive->box[box].key, name->c, 8) ? 0u : u->archive->box[box].unread;
			}
			if (waiting) {
				puts_at(u, put_number(u, 11, waiting, 1), " NEW");
			}
			if (a->may_call >> index & 1) {
				puts_at(u, 20, "calls all");
			}
			if (a->state != GN_APPS_NONE && !memcmp(name->c, a->name.c, GN_APP_NAME_SIZE)) {
				put_state(u, 31);
			}
		}
		line(u, LIST + i, index == u->app && a->count ? GN_LOOK_INVERSE : GN_LOOK_NORMAL);
	}
}

/* The application has the whole screen. */
static void draw_app(struct gn_ui *u)
{
	struct gn_apps *a = u->apps;

	if (u->draw & BODY) {
		a->dirty = UINT32_MAX;
		u->host.cursor(u->host.ctx, GN_UI_WIDTH, 0);
	}
	for (unsigned y = 0; y < GN_UI_HEIGHT; y++) {
		if (!(a->dirty >> y & 1)) {
			continue;
		}
		gn_apps_row(a, y, u->row);
		if (y == KEYS && a->state != GN_APPS_RUNNING) {
			memset(u->row, ' ', GN_UI_WIDTH);
			puts_at(u, put_state(u, put(u, 1, 10, a->name.c, app_len(&a->name)) + 1), "   Esc back");
			line(u, y, GN_LOOK_INVERSE);
		} else {
			line(u, y, GN_LOOK_NORMAL);
		}
	}
	a->dirty = 0;
}

/* --------------------------------- typing --------------------------------- */

static size_t most(const struct gn_ui *u)
{
	switch (u->typing) {
	case LETTER:
		return same(u->who, everybody) ? 134 : GN_LETTER_MAX;
	case NAME:
	case TO:
		return GN_NAME_MAX;
	case ADDRESS:
	case OWN_ADDRESS:
		return 15;
	case TIME:
		return 16;
	case CODE:
		return 4;
	default:
		return 0;
	}
}

static void type(struct gn_ui *u, enum typing what)
{
	u->typing = (uint8_t)what;
	u->len = 0;
	u->at = 0;
	u->draw |= INPUT | FOOT;
}

static size_t characters(const uint8_t *text, size_t len)
{
	const uint8_t *p = text;
	size_t n = 0;

	while (p < text + len) {
		gn_text_next(&p, text + len);
		n++;
	}
	return n;
}

static void draw_typed(struct gn_ui *u, unsigned y, unsigned rows)
{
	const size_t at = characters(u->text, u->at);
	const uint8_t *p = u->text, *const end = u->text + u->len;

	for (unsigned i = 0; i < rows; i++) {
		for (unsigned x = 0; x < TYPED_WIDTH && p < end; x++) {
			u->row[1 + x] = gn_text_cell(gn_text_next(&p, end));
		}
		line(u, y + i, GN_LOOK_BRIGHT);
	}
	u->host.cursor(u->host.ctx, 1 + (unsigned)at % TYPED_WIDTH, y + (unsigned)at / TYPED_WIDTH);
}

/* Whom the name or address typed means; nobody if it is nobody's. */
static struct gn_addr meant(struct gn_ui *u)
{
	struct gn_addr addr;

	return gn_text_to_address(u->text, u->len, &addr) ?
		       addr :
		       gn_contacts_get(u->contacts, gn_contacts_find(u->contacts, u->text, u->len));
}

static void draw_input(struct gn_ui *u)
{
	static const char *const prompts[] = {
		[NOTHING] = "",
		[LETTER] = "",
		[TO] = "Write to (name or address):",
		[NAME] = "Name:",
		[ADDRESS] = "Their address, like 01.03.07.12:",
		[OWN_ADDRESS] = "Your address, like 01.03.07.12:",
		[TIME] = "Date and time, like 2026-12-24 18:30:",
		[CODE] = "The four digits:",
		[DELETE_BOX] = "Delete this conversation for good? Y or N",
		[DELETE_PERSON] = "Take them out of the address book? Y or N",
		[KEEP_OTHERS] = "Somebody uses it already. May they go on? Y or N",
		[DELETE_APP] = "Delete it, with all that it has stored? Y or N",
		[REPLACE_APP] = "It is there already. Replace it? What it has stored stays. Y or N",
		[OTHER_APP] = "Another one is running, and only one can. Stop that? Y or N",
		[FORGET_KEYS] = "Forget this keyboard? Y or N",
	};

	if (u->view == TALK) {
		memset(u->row, '-', GN_UI_WIDTH);
		if (u->typing == LETTER && u->len) {
			const unsigned x = put_number(u, 68, u->len, 1);

			put_number(u, puts_at(u, x, "/"), (unsigned)most(u), 1);
		}
		line(u, RULE, GN_LOOK_DIM);
		if (u->typing == LETTER) {
			draw_typed(u, TALK_TYPED, 3);
			return;
		}
		say(u, TALK_TYPED, GN_LOOK_DIM, "You cannot answer here. Write to the sender instead.");
		line(u, TALK_TYPED + 1, GN_LOOK_NORMAL);
		line(u, TALK_TYPED + 2, GN_LOOK_NORMAL);
	} else {
		say(u, PROMPT, GN_LOOK_NORMAL, prompts[u->typing]);
		if (u->typing != LETTER && most(u)) { /* a letter not sent yet does not show here */
			if (u->typing == TO && u->len) {
				const struct gn_addr addr = meant(u);

				if (same(addr, nobody)) {
					puts_at(u, 32, "nobody");
				} else {
					put_address(u, put_who(u, 32, 60, addr) + 2, addr);
				}
				show(u, PROMPT, 32, GN_UI_WIDTH, GN_LOOK_DIM);
			}
			draw_typed(u, TYPED, 1);
			return;
		}
		line(u, TYPED, GN_LOOK_NORMAL);
	}
	u->host.cursor(u->host.ctx, GN_UI_WIDTH, 0);
}

static void draw_foot(struct gn_ui *u)
{
	static const char *const keys[] = {
		[HOME] = "Enter open  N write  E to all  P people  A apps  T Terminal  D delete  L light",
		[TALK] = "Enter send   Up/Down older/newer   Tab about them   Esc back",
		[PEOPLE] = "Enter write   A add   I about them   D delete   Esc back",
		[PERSON] = "N name   W write   D delete   Esc back",
		[SELF] = "A address  T clock  P pair  B keyboard  S sound  L + - light  Esc back",
		[PAIR] = "Enter choose   R start over   Esc back",
		[CONFLICT] = "Y accept the other key   N keep the one so far   Esc later",
		[APPS] = "Enter start   S stop   B may call all   C copy from card   D delete   Esc back",
		[WIRELESS] = "S look for one   Enter choose   F forget it   Esc back",
	};
	const char *notice = u->notice;

	if (!notice && u->trouble) {
		notice = "The memory does not take anything. New messages wait in the radio part.";
	}
	if (!notice && u->conflicts && u->view == HOME) {
		notice = "Somebody uses an address with another key than before. Press K.";
	}
	say(u, NOTICE, GN_LOOK_BRIGHT, notice ? notice : "");
	say(u, KEYS, GN_LOOK_DIM,
	    u->typing > LETTER && most(u) ? "Enter done   Esc cancel" :
	    u->typing > LETTER            ? "Y yes   N no" :
	    u->view == CONFLICT && same(u->rival, u->post->status.address) ?
					    "A change your address   N next   Esc later" :
	    u->view == TALK && u->strangers ? "Enter write to this one   Up/Down older/newer   Tab about them   Esc back" :
	    u->view == APPS && u->apps->card ? "Enter copy to the Terminal   Esc back" :
					    keys[u->view]);
}

/* --------------------------------- moving --------------------------------- */

static void go(struct gn_ui *u, enum view view)
{
	u->view = (uint8_t)view;
	u->draw = ALL;
	if (u->typing != LETTER) {
		u->typing = NOTHING;
	}
	if (view == PERSON || view == SELF) {
		u->want |= PEER;
		u->has_peer = false;
	}
}

static void talk_to(struct gn_ui *u, struct gn_addr who, bool strangers)
{
	/* What was typed for them and not sent is still there. */
	const bool kept = u->typing == LETTER && !strangers && same(u->draft, who);

	u->who = who;
	u->strangers = strangers;
	u->back = 0;
	if (!kept) {
		type(u, strangers ? NOTHING : LETTER);
		u->draft = who;
	}
	go(u, TALK);
}

static struct gn_addr key_of(const struct gn_ui *u, uint8_t box)
{
	struct gn_addr who;

	memcpy(who.b, u->archive->box[box].key, GN_ADDR_SIZE);
	return who;
}

static void open_box(struct gn_ui *u, uint8_t box)
{
	const struct gn_addr who = key_of(u, box);

	talk_to(u, box == GN_BOX_STRANGE_CALLS ? nobody : who, box == GN_BOX_STRANGE_CALLS);
}

static void person(struct gn_ui *u, struct gn_addr who)
{
	u->before = u->view;
	u->who = who;
	go(u, PERSON);
}

static void move_box(struct gn_ui *u, bool down)
{
	const uint8_t chosen = chosen_box(u);
	/* At the top one stays with the newest, whichever that becomes. */
	uint8_t box = gn_archive_box(u->archive, UINT32_MAX), above = box;

	for (; box != GN_NO_BOX && box != chosen; box = gn_archive_box(u->archive, u->archive->box[box].last)) {
		above = box;
	}
	if (box == GN_NO_BOX) {
		return;
	}
	if (down) {
		const uint8_t below = gn_archive_box(u->archive, u->archive->box[box].last);

		u->box = below == GN_NO_BOX ? box : below;
	} else {
		u->box = above == gn_archive_box(u->archive, UINT32_MAX) ? GN_NO_BOX : above;
	}
	u->draw |= BODY;
}

/* ---------------------------------- keys ---------------------------------- */

static void send_letter(struct gn_ui *u)
{
	if (!u->len) {
		return;
	}
	if (gn_archive_compose(u->archive, u->who, false, now_is(u), u->text, u->len)) {
		type(u, LETTER);
		u->back = 0;
		u->draw = ALL;
	} else {
		u->notice = u->archive->unsent >= GN_MAX_UNSENT ? "Too many messages have not left yet. Try again later." :
								  "This could not be stored. Try again.";
	}
}

/* What was typed is complete. */
static void typed(struct gn_ui *u)
{
	const uint8_t what = u->typing;
	struct gn_addr addr;
	uint32_t time;

	switch (what) {
	case LETTER:
		send_letter(u);
		return;
	case TO:
		addr = meant(u);
		if (same(addr, nobody)) {
			u->notice = "There is nobody of that name in the address book, and it is no address.";
		} else if (same(addr, u->post->status.address)) {
			u->notice = "That is your own address.";
		} else {
			talk_to(u, addr, false);
		}
		return;
	case ADDRESS:
		if (!gn_text_to_address(u->text, u->len, &addr)) {
			u->notice = "An address is four numbers up to 255 with dots between them.";
			return;
		}
		person(u, addr);
		type(u, NAME);
		return;
	case NAME:
		if (gn_contacts_set(u->contacts, u->who, u->text, u->len)) {
			type(u, NOTHING);
			u->draw = ALL;
		} else {
			u->notice = !u->len ? "Type a name." :
				    u->contacts->count == GN_CONTACTS ? "The address book is full." : try_later;
		}
		return;
	case OWN_ADDRESS:
		if (!gn_text_to_address(u->text, u->len, &addr) || addr.b[3] < 1 || addr.b[3] > 127) {
			u->notice = "Four numbers with dots between them; the last one from 1 to 127.";
			return;
		}
		u->own = addr;
		u->want |= SET_ADDRESS;
		break;
	case TIME:
		time = gn_text_to_time(u->text, u->len);
		if (!time || !u->host.set_time(u->host.ctx, time)) {
			u->notice = time ? try_later : "Like this: 2026-12-24 18:30";
			return;
		}
		break;
	case CODE:
		for (int i = 0; i < 4; i++) {
			if (u->len != 4 || u->text[i] < '1' || u->text[i] > '6') {
				u->notice = "Four digits from 1 to 6.";
				return;
			}
		}
		memcpy(u->key, u->text, 4);
		u->want |= ENTER;
		u->step = GN_PAIR_CHECKING;
		break;
	default:
		return;
	}
	type(u, NOTHING);
	u->draw = ALL;
}

static bool edit(struct gn_ui *u, uint32_t key)
{
	uint8_t bytes[4];
	size_t len;

	switch (key) {
	case GN_KEY_LEFT:
		while (u->at && (u->text[--u->at] & 0xC0) == 0x80) {
		}
		break;
	case GN_KEY_RIGHT:
		while (u->at < u->len && ++u->at < u->len && (u->text[u->at] & 0xC0) == 0x80) {
		}
		break;
	case GN_KEY_BACKSPACE: {
		const uint8_t end = u->at;

		while (u->at && (u->text[--u->at] & 0xC0) == 0x80) {
		}
		memmove(u->text + u->at, u->text + end, (size_t)u->len - end);
		u->len = (uint8_t)(u->len - (end - u->at));
		break;
	}
	default:
		if (key < 0x20 || (key >= 0x7F && key < 0xA0) || (key >= 0xD800 && key < 0xF900) || key > 0x10FFFF) {
			return false;
		}
		len = gn_text_put(bytes, key);
		if (u->len + len > most(u)) {
			u->notice = u->typing == LETTER ? "No longer than this. Send it, and go on in the next." : NULL;
			return true;
		}
		memmove(u->text + u->at + len, u->text + u->at, (size_t)u->len - u->at);
		memcpy(u->text + u->at, bytes, len);
		u->at = (uint8_t)(u->at + len);
		u->len = (uint8_t)(u->len + len);
	}
	u->draw |= INPUT;
	return true;
}

static void list_apps(struct gn_ui *u, bool card)
{
	u->app = 0;
	if (!gn_apps_list(u->apps, card)) {
		if (card) {
			gn_apps_list(u->apps, false);
		}
		u->notice = card ? "There is no card, or it cannot be read." : try_later;
	}
	go(u, APPS);
}

static void start_app(struct gn_ui *u)
{
	if (gn_apps_start(u->apps, &u->apps->list[u->app])) {
		go(u, APP);
	} else {
		u->notice = try_later;
	}
}

/* The answer to a question. */
static void answer(struct gn_ui *u, bool yes)
{
	const uint8_t what = u->typing;

	type(u, NOTHING);
	u->draw = ALL;
	if (what == KEEP_OTHERS) {
		u->take_over = !yes;
		u->want |= CHOOSE;
	} else if (what == FORGET_KEYS && yes) {
		u->want |= KEYS_FORGET;
	} else if (what == DELETE_APP && yes) {
		gn_apps_delete(u->apps, &u->apps->list[u->app]);
	} else if (what == REPLACE_APP && yes) {
		gn_apps_copy(u->apps, &u->apps->list[u->app]);
	} else if (what == OTHER_APP && yes) {
		start_app(u);
	} else if (what == DELETE_BOX && yes) {
		const uint8_t box = talk_box(u);

		if (box != GN_NO_BOX && !gn_archive_delete(u->archive, box)) {
			u->notice = try_later;
		}
		u->box = GN_NO_BOX;
	} else if (what == DELETE_PERSON && yes) {
		if (!gn_contacts_remove(u->contacts, u->who)) {
			u->notice = try_later;
		}
		u->person = u->person && u->person >= u->contacts->count ? (uint8_t)(u->contacts->count - 1) : u->person;
		if (u->view == PERSON) {
			go(u, (enum view)u->before);
		}
	}
}

static void key_home(struct gn_ui *u, uint32_t key)
{
	const uint8_t box = chosen_box(u);

	switch (key) {
	case GN_KEY_UP:
	case GN_KEY_DOWN:
		move_box(u, key == GN_KEY_DOWN);
		break;
	case GN_KEY_ENTER:
		if (box != GN_NO_BOX) {
			open_box(u, box);
		}
		break;
	case 'n':
		type(u, TO);
		break;
	case 'e':
		talk_to(u, everybody, false);
		break;
	case 'a':
		list_apps(u, false);
		break;
	case 'p':
		u->person = 0;
		go(u, PEOPLE);
		break;
	case 't':
		go(u, SELF);
		break;
	case 'k':
		if (u->conflicts) {
			u->rival_index = 0;
			u->rival = nobody;
			u->want |= RIVAL;
			go(u, CONFLICT);
		}
		break;
	case 'd':
		if (box != GN_NO_BOX) {
			/* That one, whatever comes meanwhile. */
			u->who = key_of(u, box);
			u->strangers = box == GN_BOX_STRANGE_CALLS;
			type(u, DELETE_BOX);
		}
		break;
	default:
		break;
	}
}

/* Who has called, in the newest call on the display. */
static bool caller(struct gn_ui *u, struct gn_addr *who)
{
	const uint8_t box = talk_box(u);
	uint8_t text[GN_LETTER_MAX];
	struct gn_letter l;

	if (box == GN_NO_BOX || !gn_archive_letter(u->archive, box, u->back, &l, text) || l.state != GN_LETTER_RECEIVED) {
		return false;
	}
	*who = l.who;
	return true;
}

static void key_talk(struct gn_ui *u, uint32_t key)
{
	const uint8_t box = talk_box(u);
	struct gn_addr who;

	switch (key) {
	case GN_KEY_UP:
		if (box != GN_NO_BOX && u->back + 1u < u->archive->box[box].count) {
			u->back++;
			u->draw |= BODY;
		}
		break;
	case GN_KEY_DOWN:
		if (u->back) {
			u->back--;
			u->draw |= BODY;
		}
		break;
	case GN_KEY_TAB:
		if (!u->strangers && !same(u->who, everybody)) {
			person(u, u->who);
		} else if (caller(u, &who)) {
			person(u, who);
			u->before = HOME;
		}
		break;
	case GN_KEY_ENTER: /* only if nothing can be typed here */
		if (u->strangers && caller(u, &who)) {
			talk_to(u, who, false);
		}
		break;
	case GN_KEY_ESCAPE:
		go(u, HOME);
		break;
	default:
		break;
	}
}

static void key_people(struct gn_ui *u, uint32_t key)
{
	const struct gn_addr who = gn_contacts_get(u->contacts, u->person);

	if (key == GN_KEY_ESCAPE) {
		go(u, HOME);
	} else if (key == 'a') {
		type(u, ADDRESS);
	} else if (!u->contacts->count) {
		return;
	} else if (key == GN_KEY_UP && u->person) {
		u->person--;
		u->draw |= BODY;
	} else if (key == GN_KEY_DOWN && u->person + 1 < u->contacts->count) {
		u->person++;
		u->draw |= BODY;
	} else if (key == GN_KEY_ENTER) {
		talk_to(u, who, false);
	} else if (key == 'i') {
		person(u, who);
	} else if (key == 'd') {
		u->who = who;
		type(u, DELETE_PERSON);
	}
}

static void key_person(struct gn_ui *u, uint32_t key)
{
	uint8_t name[GN_NAME_MAX];
	const size_t len = gn_contacts_name(u->contacts, u->who, name);

	if (key == GN_KEY_ESCAPE) {
		if (u->before == TALK) {
			talk_to(u, u->who, false);
		} else {
			go(u, (enum view)u->before);
		}
	} else if (key == 'n') {
		type(u, NAME);
		memcpy(u->text, name, len);
		u->len = u->at = (uint8_t)len;
	} else if (key == 'w' || key == GN_KEY_ENTER) {
		talk_to(u, u->who, false);
	} else if (key == 'd' && len) {
		type(u, DELETE_PERSON);
	}
}

static void remember(struct gn_ui *u)
{
	const struct gn_fs *fs = &u->archive->fs;

	if (!fs->write(fs->ctx, light_path, 0, u->light, sizeof(u->light))) {
		u->notice = "This will be forgotten when switched off.";
	}
}

static void key_self(struct gn_ui *u, uint32_t key)
{
	if (key == GN_KEY_ESCAPE) {
		go(u, HOME);
	} else if (key == 'a') {
		type(u, OWN_ADDRESS);
	} else if (key == 't') {
		type(u, TIME);
	} else if (key == 's') {
		u->light[3] = (uint8_t)((u->light[3] + 1) % (GN_LOUDEST + 1));
		u->draw |= BODY;
		if (u->light[3]) {
			u->host.ring(u->host.ctx, u->light[3]);
		}
		remember(u);
	} else if (key == 'p') {
		u->found_count = 0;
		u->chosen = 0;
		u->step = GN_PAIR_IDLE;
		u->want |= SEEK;
		go(u, PAIR);
	} else if (key == 'b') {
		u->found_count = 0;
		u->chosen = 0;
		u->step = GN_KEYS_NONE;
		u->want |= KEYS_STATE;
		go(u, WIRELESS);
	}
}

static bool choose(struct gn_ui *u, uint32_t key)
{
	if (key == GN_KEY_UP && u->chosen) {
		u->chosen--;
	} else if (key == GN_KEY_DOWN && u->chosen + 1 < u->found_count) {
		u->chosen++;
	} else {
		return false;
	}
	u->draw |= BODY;
	return true;
}

static void key_wireless(struct gn_ui *u, uint32_t key)
{
	if (key == GN_KEY_ESCAPE) {
		u->want = (uint16_t)((u->want & ~(KEYS_SEEK | KEYS_CHOOSE | KEYS_STATE)) | KEYS_STOP);
		go(u, SELF);
	} else if (key == 's') {
		u->found_count = 0;
		u->chosen = 0;
		u->want |= KEYS_SEEK;
		u->draw |= BODY;
	} else if (key == 'f' && (u->step == GN_KEYS_AWAY || u->step == GN_KEYS_HERE)) {
		type(u, FORGET_KEYS);
	} else if (!choose(u, key) && key == GN_KEY_ENTER && u->found_count) {
		memcpy(u->key, u->found[u->chosen].id, 8);
		u->want |= KEYS_CHOOSE;
	}
}

static void key_pair(struct gn_ui *u, uint32_t key)
{
	const bool list = u->step == GN_PAIR_SEEKING || u->step >= GN_PAIR_WRONG;

	if (key == GN_KEY_ESCAPE) {
		u->want = (uint16_t)((u->want & ~(SEEK | CHOOSE | ENTER | STATE)) | STOP);
		go(u, SELF);
	} else if (key == 'r') {
		u->found_count = 0;
		u->chosen = 0;
		u->want |= SEEK;
		u->draw |= BODY;
	} else if (list && u->found_count && !choose(u, key) && key == GN_KEY_ENTER) {
		memcpy(u->key, u->found[u->chosen].id, 8);
		if (u->found[u->chosen].owned) {
			type(u, KEEP_OTHERS);
		} else {
			u->take_over = false;
			u->want |= CHOOSE;
		}
	}
}

static void key_conflict(struct gn_ui *u, uint32_t key)
{
	const bool ours = same(u->rival, u->post->status.address);

	if (key == GN_KEY_ESCAPE) {
		go(u, HOME);
	} else if (u->want || u->asked || same(u->rival, nobody)) {
		return; /* it is not what the screen shows any more */
	} else if (key == 'a' && ours) {
		go(u, SELF);
		type(u, OWN_ADDRESS);
	} else if (key == 'y' && !ours) {
		u->want |= ACCEPT;
	} else if (key == 'n') {
		u->rival_index++;
		u->want |= RIVAL;
		u->draw |= BODY;
	}
}

static bool light_is_valid(const uint8_t light[4])
{
	return light[3] <= GN_LOUDEST && light[0] <= 1 && light[1] >= 1 && light[1] <= GN_LIGHT_LEVELS && light[2] >= 1 && light[2] <= GN_LIGHT_LEVELS;
}

/* False if the key is not for the light. */
static bool key_light(struct gn_ui *u, uint32_t key, bool typing)
{
	uint8_t light[4];

	memcpy(light, u->light, sizeof(light));
	if (key == GN_KEY_LIGHT || (key == 'l' && !typing)) {
		light[0] = !light[0];
	} else if (key == GN_KEY_BRIGHTER || (key == '+' && !typing)) {
		light[1 + light[0]]++;
	} else if (key == GN_KEY_DARKER || (key == '-' && !typing)) {
		light[1 + light[0]]--;
	} else {
		return false;
	}
	if (light_is_valid(light)) {
		u->draw |= light[0] != u->light[0] ? ALL : u->view == SELF ? BODY : 0;
		memcpy(u->light, light, sizeof(light));
		u->host.light(u->host.ctx, light[0], light[1 + light[0]]);
		remember(u);
	}
	return true;
}

static void key_apps(struct gn_ui *u, uint32_t key)
{
	struct gn_apps *a = u->apps;
	const struct gn_app_name *name = &a->list[u->app];
	const bool this_one = a->state != GN_APPS_NONE && !memcmp(name->c, a->name.c, GN_APP_NAME_SIZE);

	if (key == GN_KEY_ESCAPE) {
		if (a->job != GN_APPS_IDLE) {
			gn_apps_cancel(a);
			u->draw |= BODY;
		} else if (a->card) {
			list_apps(u, false);
		} else {
			go(u, HOME);
		}
	} else if (a->job != GN_APPS_IDLE) {
		return;
	} else if (key == 'c' && !a->card) {
		list_apps(u, true);
	} else if (!a->count) {
		return;
	} else if (key == GN_KEY_UP && u->app) {
		u->app--;
		u->draw |= BODY;
	} else if (key == GN_KEY_DOWN && u->app + 1 < a->count) {
		u->app++;
		u->draw |= BODY;
	} else if (key == GN_KEY_ENTER && a->card) {
		if (gn_apps_installed(a, name)) {
			type(u, REPLACE_APP);
		} else {
			gn_apps_copy(a, name);
		}
	} else if (a->card) {
		return;
	} else if (key == GN_KEY_ENTER) {
		if (this_one && a->state == GN_APPS_RUNNING) {
			go(u, APP);
		} else if (a->state == GN_APPS_RUNNING) {
			type(u, OTHER_APP);
		} else {
			start_app(u);
		}
	} else if (key == 's' && this_one) {
		gn_apps_stop(a);
		u->draw |= BODY;
	} else if (key == 'b') {
		if (!gn_apps_allow(a, u->app, !(a->may_call >> u->app & 1))) {
			u->notice = try_later;
		}
		u->draw |= BODY;
	} else if (key == 'd') {
		type(u, DELETE_APP);
	}
}

void gn_ui_key(struct gn_ui *u, uint32_t key)
{
	static void (*const views[])(struct gn_ui *, uint32_t) = {
		[HOME] = key_home, [TALK] = key_talk, [PEOPLE] = key_people, [PERSON] = key_person,
		[SELF] = key_self, [PAIR] = key_pair, [CONFLICT] = key_conflict,
		[APPS] = key_apps, [WIRELESS] = key_wireless,
	};
	/* On a Turkish keyboard the key I gives a dotless i. */
	const uint32_t small = key >= 'A' && key <= 'Z' ? key + 0x20 : key == 0x131 || key == 0x130 ? 'i' : key;
	const bool here = u->typing && (u->typing != LETTER || u->view == TALK);

	gn_ui_back(u);
	if (u->notice) {
		u->notice = NULL;
		u->draw |= FOOT;
	}
	if (key_light(u, small, here || u->view == APP)) {
		;
	} else if (u->view == APP) {
		/* This one it never gets, so there is always a way out. */
		if (key == GN_KEY_ESCAPE) {
			go(u, APPS);
		} else {
			gn_apps_key(u->apps, key);
		}
	} else if (here && !most(u)) {
		if (small == 'y' || small == 'n' || key == GN_KEY_ESCAPE) {
			if (key == GN_KEY_ESCAPE) {
				type(u, NOTHING);
			} else {
				answer(u, small == 'y');
			}
		}
	} else if (here && key == GN_KEY_ENTER) {
		typed(u);
	} else if (here && edit(u, key)) {
		;
	} else if (here && u->typing != LETTER) {
		if (key == GN_KEY_ESCAPE) {
			type(u, NOTHING);
			if (u->view == PAIR) {
				u->want |= SEEK; /* that Adapter was not the right one */
			}
		}
	} else {
		views[u->view](u, small);
	}
	if (u->notice) {
		u->draw |= FOOT;
	}
}

/* ------------------------------ the ESP32-C3 ------------------------------ */

static void on_pairing(struct gn_ui *u, const struct gn_pairing_view *p)
{
	uint8_t id[8];
	const bool had = u->chosen < u->found_count;

	if (u->want & (SEEK | CHOOSE | ENTER | STOP) || u->view != PAIR) {
		return; /* it is about to change */
	}
	memcpy(id, u->found[u->chosen % GN_SCREEN_FOUND].id, 8);
	u->found_count = p->count;
	u->chosen = u->chosen < p->count ? u->chosen : 0;
	for (uint8_t i = 0; i < p->count; i++) {
		memcpy(u->found[i].id, p->found[i].id, 8);
		u->found[i].owned = p->found[i].owned;
		u->found[i].strength = p->found[i].strength;
		if (had && u->chosen && !memcmp(id, p->found[i].id, 8)) {
			u->chosen = i; /* the same one, wherever it is now */
		}
	}
	u->step = (uint8_t)p->step;
	if (u->step == GN_PAIR_IDLE) {
		u->want |= SEEK; /* the ESP32-C3 has restarted */
	}
	if (u->step == GN_PAIR_CODE && u->typing != CODE) {
		type(u, CODE);
	} else if (u->step != GN_PAIR_CODE && u->typing == CODE) {
		type(u, NOTHING);
	}
	u->draw |= BODY | FOOT;
}

static void on_keys(struct gn_ui *u, const struct gn_keys_view *k)
{
	const uint8_t was = u->chosen;

	if (u->want & (KEYS_SEEK | KEYS_CHOOSE | KEYS_FORGET | KEYS_STOP) || u->view != WIRELESS) {
		return;
	}
	memcpy(u->key, u->found[was].id, 8);
	u->chosen = 0;
	for (uint8_t i = 0; i < k->count; i++) {
		if (was < u->found_count && was && !memcmp(u->key, k->found[i].id, 8)) {
			u->chosen = i;
		}
		memcpy(u->found[i].id, k->found[i].id, 8);
		u->found[i].strength = k->found[i].strength;
	}
	u->found_count = k->step == GN_KEYS_SEEKING ? k->count : 0;
	u->step = (uint8_t)k->step;
	u->code = k->code % 1000000;
	u->draw |= BODY;
}

static void on_conflict(struct gn_ui *u, const struct gn_reply *r)
{
	if (r->status == GN_OK) {
		u->rival = r->is.conflict.addr;
		memcpy(u->print, r->is.conflict.known, GN_FINGERPRINT_SIZE);
		memcpy(u->offered, r->is.conflict.offered, GN_FINGERPRINT_SIZE);
		memcpy(u->key, r->is.conflict.key, GN_KEY_SIZE);
		u->draw |= BODY | FOOT;
		return;
	}
	u->conflicts = u->conflicts && r->status != GN_NONE;
	if (u->view == CONFLICT) {
		go(u, HOME);
	}
}

void gn_ui_reply(struct gn_ui *u, const struct gn_reply *r)
{
	u->asked = 0;
	switch (r->kind) {
	case GN_PEER:
		if (u->want & PEER || (u->view != PERSON && u->view != SELF)) {
			break; /* that was for somebody else */
		}
		u->has_peer = true;
		u->peer_known = r->status == GN_OK && r->is.peer.fingerprint;
		if (r->status == GN_OK) {
			u->cost = r->is.peer.cost;
			u->iface = r->is.peer.iface;
			u->peer_conflict = r->is.peer.conflict;
		}
		if (u->peer_known) {
			memcpy(u->print, r->is.peer.fingerprint, GN_FINGERPRINT_SIZE);
		}
		u->draw |= BODY;
		break;
	case GN_PAIR_STATE:
		if (r->status == GN_OK) {
			on_pairing(u, &r->is.pairing);
		}
		break;
	case GN_KEYS_STATE:
		if (r->status == GN_OK) {
			on_keys(u, &r->is.keys);
		}
		break;
	case GN_KEYS_SEEK:
	case GN_KEYS_CHOOSE:
	case GN_KEYS_FORGET:
		u->want |= u->view == WIRELESS ? KEYS_STATE : 0;
		break;
	case GN_PAIR_SEEK:
	case GN_PAIR_CHOOSE:
	case GN_PAIR_ENTER:
		if (r->status != GN_OK) {
			u->notice = r->status == GN_NO_ADDRESS ? "Choose an address first." : try_later;
			u->draw |= FOOT;
		}
		u->want |= STATE;
		break;
	case GN_CONFLICT:
		if (!(u->want & RIVAL) && u->view == CONFLICT) {
			on_conflict(u, r);
		}
		break;
	case GN_ACCEPT:
		u->notice = r->status == GN_OK ? "Accepted. From now on this is their key." : try_later;
		u->rival = nobody;
		u->want |= RIVAL;
		u->draw |= BODY | FOOT;
		break;
	case GN_SET_ADDRESS:
		if (r->status == GN_OK) {
			u->post->status.address = u->own; /* the ESP32-C3 restarts, and says so soon */
			u->notice = "This is your address now. If you have an Adapter, pair with it again.";
			u->want |= u->view == SELF ? PEER : 0;
			u->has_peer = false;
		} else {
			u->notice = try_later;
		}
		u->draw = ALL;
		break;
	default:
		break;
	}
}

void gn_ui_news(struct gn_ui *u, uint8_t news)
{
	if (news & GN_NEWS_CONFLICT && !u->conflicts) {
		u->conflicts = true;
		u->draw |= FOOT;
	}
	if (news & (GN_NEWS_PAIRING | GN_NEWS_STATUS) && u->view == PAIR) {
		u->want |= STATE;
	}
	if (news & (GN_NEWS_KEYS | GN_NEWS_STATUS) && u->view == WIRELESS) {
		u->want |= KEYS_STATE;
	} else if (news & GN_NEWS_KEYS) {
		u->want |= KEYS_STOP;
	}
}

void gn_ui_changed(struct gn_ui *u)
{
	u->draw |= u->view == HOME || u->view == TALK || u->view == SELF || u->view == APPS ? BAR | BODY : BAR;
}

void gn_ui_silent(struct gn_ui *u, bool silent)
{
	u->silent = silent;
	u->draw |= BAR;
}

void gn_ui_trouble(struct gn_ui *u, bool trouble)
{
	u->trouble = trouble;
	u->draw |= FOOT;
}

void gn_ui_power(struct gn_ui *u, uint8_t percent, bool cable)
{
	u->battery = percent;
	u->cable = cable;
	u->draw |= u->view == SELF ? BAR | BODY : BAR;
}

void gn_ui_ring(struct gn_ui *u, uint8_t box, bool watched)
{
	if (u->light[3] && !(watched && u->view == TALK && box == talk_box(u))) {
		u->host.ring(u->host.ctx, u->light[3]);
	}
}

void gn_ui_away(struct gn_ui *u)
{
	u->away = true;
}

void gn_ui_back(struct gn_ui *u)
{
	u->draw |= u->away && u->view == TALK ? BODY : 0; /* now it has been read */
	u->away = false;
}

static void ask(struct gn_ui *u, int64_t now)
{
	const uint16_t what = (uint16_t)(u->want & -u->want);

	switch (what) {
	case STOP:
		gn_screen_ask(u->screen, GN_PAIR_STOP, now);
		break;
	case SEEK:
		gn_screen_ask(u->screen, GN_PAIR_SEEK, now);
		break;
	case CHOOSE:
		gn_screen_choose(u->screen, u->key, u->take_over, now);
		break;
	case ENTER:
		gn_screen_enter(u->screen, (const char *)u->key, now);
		break;
	case SET_ADDRESS:
		gn_screen_set_address(u->screen, u->own, now);
		break;
	case ACCEPT:
		gn_screen_accept(u->screen, u->rival, u->key, now);
		break;
	case RIVAL:
		gn_screen_conflict(u->screen, u->rival_index, now);
		break;
	case PEER:
		gn_screen_peer(u->screen, u->view == SELF ? u->post->status.address : u->who, now);
		break;
	case KEYS_STOP:
		gn_screen_ask(u->screen, GN_KEYS_STOP, now);
		break;
	case KEYS_FORGET:
		gn_screen_ask(u->screen, GN_KEYS_FORGET, now);
		break;
	case KEYS_SEEK:
		gn_screen_ask(u->screen, GN_KEYS_SEEK, now);
		break;
	case KEYS_CHOOSE:
		gn_screen_choose_keys(u->screen, u->key, now);
		break;
	case KEYS_STATE:
		gn_screen_ask(u->screen, GN_KEYS_STATE, now);
		break;
	default:
		gn_screen_ask(u->screen, GN_PAIR_STATE, now);
	}
	u->asked = 1;
	u->want = (uint16_t)(u->want & ~what);
}

/* ----------------------------------- all ---------------------------------- */

void gn_ui_init(struct gn_ui *u, const struct gn_ui_host *host, struct gn_archive *archive, struct gn_post *post,
		struct gn_contacts *contacts, struct gn_apps *apps)
{
	memset(u, 0, sizeof(*u));
	u->host = *host;
	u->archive = archive;
	u->post = post;
	u->screen = post->screen;
	u->contacts = contacts;
	u->apps = apps;
	u->box = GN_NO_BOX;
	u->battery = UINT8_MAX;
	if (!archive->fs.read(archive->fs.ctx, light_path, 0, u->light, sizeof(u->light)) || !light_is_valid(u->light)) {
		memcpy(u->light, (const uint8_t[]){0, 3, GN_LIGHT_LEVELS, 2}, sizeof(u->light));
	}
	gn_ui_redraw(u);
}

void gn_ui_redraw(struct gn_ui *u)
{
	u->host.light(u->host.ctx, u->light[0], u->light[1 + u->light[0]]);
	u->draw = ALL;
	memset(u->row, ' ', sizeof(u->row));
}

void gn_ui_run(struct gn_ui *u, int64_t now)
{
	static void (*const views[])(struct gn_ui *) = {
		[HOME] = draw_home, [TALK] = draw_talk, [PEOPLE] = draw_people, [PERSON] = draw_person,
		[SELF] = draw_self, [PAIR] = draw_pair, [CONFLICT] = draw_conflict,
		[APPS] = draw_apps, [APP] = draw_app, [WIRELESS] = draw_wireless,
	};
	const uint32_t minute = now_is(u) / 60;
	const enum gn_apps_job job = u->apps->job;

	/* Nothing works without an address. */
	if (u->post->has_status && same(u->post->status.address, nobody) && u->typing != OWN_ADDRESS &&
	    !(u->want & SET_ADDRESS) && !u->asked) {
		go(u, SELF);
		type(u, OWN_ADDRESS);
		u->want = 0;
	}
	if (u->want && !gn_screen_busy(u->screen)) {
		ask(u, now);
	}
	if (gn_apps_run(u->apps, now)) {
		if (u->view == APPS && u->apps->job == GN_APPS_IDLE && job != GN_APPS_IDLE) {
			list_apps(u, false);
			for (uint8_t i = 0; i < u->apps->count; i++) {
				u->app = memcmp(u->apps->list[i].c, u->apps->job_name.c, GN_APP_NAME_SIZE) ? u->app : i;
			}
			u->notice = u->apps->job_failed ? "That did not work: something could not be read or stored." : u->notice;
		}
		u->draw |= u->view == APP ? ALL : u->view == APPS || u->view == HOME ? BODY : 0;
	}
	if (u->view == APP) {
		draw_app(u);
		u->draw = 0;
	}
	if (minute != u->minute) {
		/* At midnight the times in the list become dates. */
		u->draw |= u->view == APP ? 0 : u->view == SELF || minute / 1440 != u->minute / 1440 ? BAR | BODY : BAR;
		u->minute = minute;
	}
	if (u->draw & BODY) {
		views[u->view](u);
	}
	if (u->draw & INPUT) {
		draw_input(u);
	}
	if (u->draw & FOOT) {
		draw_foot(u);
	}
	if (u->draw & BAR) {
		draw_bar(u);
	}
	u->draw = 0;
}
