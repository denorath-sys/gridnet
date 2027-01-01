/* SPDX-License-Identifier: GPL-3.0-only */
/* The whole program of the Terminal's main processor between stand-ins for what is
 * around it: keys go in as the keyboard reports them, and what comes out is read from the
 * dots of the display. Its parts are tested on their own; here it is about how
 * they are joined, and about what breaks. */
#define _DEFAULT_SOURCE
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk.h"
#include "ds3231.h"
#include "esp32.h"
#include "keys.h"
#include "machine.h"
#include "ra8875.h"

#define CLOCK 1798093800u /* Thu 24 Dec 2026 06:30 */

static uint32_t state = 1;
static int64_t now;
static struct gn_machine m;
static struct disk disk;
static struct gn_fs fs;
static uint8_t ram[GN_FORTH_MEMORY_MAX];
static bool bad_flash, damaged, off;
static unsigned erased, pulls;
static int64_t pulled_at, pulled_before;
static bool pulled, light;
static uint8_t wire_version = GN_WIRE_VERSION;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

/* ------------------------------- what is around --------------------------- */

static void radio_sends(void *ctx, const uint8_t *data, size_t len)
{
	(void)ctx;
	while (len-- && !pulled && !off) {
		gn_machine_radio(&m, *data++, now);
	}
}

static uint8_t asked[GN_WIRE_MAX + 3];
static size_t asked_len;

static void on_to_radio(void *ctx, const uint8_t *data, size_t len)
{
	(void)ctx;
	while (len--) {
		const size_t got = gn_line_push(&esp.line, *data++);

		if (got && !esp.deaf && !pulled) {
			memcpy(asked, esp.line.buf, got);
			asked_len = got;
		}
	}
}

static unsigned comes_back_after; /* so many restarts help */

static void on_reset_radio(void *ctx, bool active)
{
	(void)ctx;
	if (active) {
		assert(!pulled && m.screen.silent);
		pulled_before = pulled_at;
		pulled_at = now;
		pulls++;
	} else if (pulled) {
		assert(now - pulled_at >= 10);
		if (comes_back_after && !--comes_back_after) {
			esp.deaf = false;
		}
	}
	pulled = active;
}

static void on_key_light(void *ctx, bool on)
{
	(void)ctx;
	light = on;
}

static unsigned rung;

static void on_ring(void *ctx, unsigned loudness)
{
	(void)ctx;
	assert(loudness >= 1 && loudness <= GN_LOUDEST);
	rung++;
}

static bool on_mount(void *ctx, bool erase)
{
	(void)ctx;
	if (erase) {
		disk_clear(&disk);
		erased++;
		bad_flash = false;
	}
	disk.cut = damaged ? 0 : -1;
	return !bad_flash;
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
	(void)ctx, (void)on;
	return true;
}

static unsigned cell = 3900;
static bool cable, button, let_go;
static bool nobody; /* otherwise the display does not go dark */

static unsigned on_battery(void *ctx)
{
	(void)ctx;
	return cell - 8 + rnd(17);
}

static bool on_cable(void *ctx)
{
	(void)ctx;
	return cable;
}

static bool on_button(void *ctx)
{
	(void)ctx;
	return button;
}

static void on_off(void *ctx)
{
	(void)ctx;
	assert(disk.cut < 0 || damaged);
	let_go = true;
}

static const struct gn_machine_host host = {
	.to_radio = on_to_radio,
	.reset_radio = on_reset_radio,
	.key_light = on_key_light,
	.ring = on_ring,
	.mount = on_mount,
	.files = &fs,
	.apps = {NULL, ram_read, ram_write, on_card},
	.display = {NULL, panel_reset, panel_wait, panel_write, panel_read},
	.clock = {NULL, ds3231_wires, ds3231_sda},
	.power = {NULL, on_battery, on_cable, on_button, on_off},
};

static void boot(void)
{
	fs = disk_fs(&disk);
	asked_len = 0;
	pulled = off = false;
	panel.held = false;
	memset(&m, 0xA5, sizeof(m));
	gn_machine_init(&m, &host, now);
}

/* Every wait is as long as the program asks for, but for what arrives. */
static void run(int64_t ms)
{
	const int64_t end = now + ms;
	int64_t next = now, busy = 0;

	while (now < end) {
		if (asked_len) {
			const size_t len = asked_len;

			asked_len = 0;
			if (asked[0] == GN_HELLO && wire_version != GN_WIRE_VERSION) {
				uint8_t other[4 + 2] = {GN_HELLO | GN_ANSWER, asked[1], GN_OK, wire_version};

				gn_wire_send(other, 4, radio_sends, NULL);
			} else {
				radio_answers(asked, len);
			}
			next = now;
		}
		if (now >= next) {
			next = gn_machine_run(&m, now);
			assert(next >= now && next <= now + 50);
			busy = next == now ? busy + 1 : 0;
			if (busy % 4) {
				continue; /* it did not even take a millisecond */
			}
		}
		now++;
		panel.since_pll++;
		panel.since_reset++;
		panel.since_power++;
		if (now % 1000 == 0) {
			m.touched_at = nobody ? m.touched_at : now;
			ds3231_pass(1);
			if (!pulled && wire_version == GN_WIRE_VERSION) {
				radio_news();
			}
		}
	}
}

static void report(unsigned key, bool down)
{
	const uint8_t first = (uint8_t)(0x80 | (down ? 0x40 : 0) | key);

	gn_machine_keyboard(&m, first, now);
	gn_machine_keyboard(&m, (uint8_t)~first, now);
}

static void press(uint32_t c)
{
	bool shift, fn;
	const unsigned key = key_for(c, &shift, &fn);

	if (shift || fn) {
		report(shift ? KEY_SHIFT : KEY_FN, true);
	}
	report(key, true);
	run(30);
	report(key, false);
	if (shift || fn) {
		report(shift ? KEY_SHIFT : KEY_FN, false);
	}
	run(10);
}

static void write_text(const char *text)
{
	while (*text) {
		press((uint8_t)*text++);
	}
}

#define MUST_SEE(text) (panel_shows(text) ? (void)0 : missing(text, __LINE__))
static void missing(const char *text, int at)
{
	char line[81];

	printf("line %d: \"%s\" is not on the display:\n", at, text);
	for (unsigned y = 0; y < GN_UI_HEIGHT; y++) {
		panel_line(y, line);
		printf("|%s|\n", line);
	}
	fflush(stdout);
	assert(!"on the display");
}

/* ---------------------------------- tests --------------------------------- */

static void first_start(void)
{
	ds3231_forget();
	boot();
	assert(light);
	run(2000);
	MUST_SEE("Welcome.");
	write_text("1.3.7.12");
	press(GN_KEY_ENTER);
	run(2000);
	MUST_SEE("GRIDNET  01.03.07.12");
	press('T');
	write_text("2026-12-24 06:30");
	press(GN_KEY_ENTER);
	MUST_SEE("Thu 24 Dec  06:30");
	assert(ds3231.shown / 60 == CLOCK / 60 && !(ds3231.reg[15] & 0x80));
	run(180000);
	MUST_SEE("Thu 24 Dec  06:33");
	press(GN_KEY_ESCAPE);
	press(GN_KEY_KEYBOARD);
	assert(!light);
	press(GN_KEY_KEYBOARD);
	assert(light);
}

static void a_letter(void)
{
	arrives(ayse, GN_MSG, 2, true, 0, "Is the bridge open?");
	run(2000);
	MUST_SEE("1 NEW");
	press(GN_KEY_ENTER);
	MUST_SEE("Is the bridge open?");
	press('W');
	write_text("Yes, until 9.");
	press(GN_KEY_ENTER);
	run(3000);
	MUST_SEE("Yes, until 9.");
	press(GN_KEY_ESCAPE);
	boot();
	run(3000);
	MUST_SEE("Yes, until 9.");
	MUST_SEE("06:3");
}

static void time_goes_on(void)
{
	/* The power fails while the clock sends: it holds its wire. */
	for (unsigned cut = 0; cut < 300; cut += 7) {
		uint32_t time;

		for (unsigned i = 0; i < cut; i++) { /* clocks of a transfer nobody has finished */
			ds3231_wires(NULL, false, i < 9 ? i == 1 || i == 2 || i == 4 || i == 8 : true);
			ds3231_wires(NULL, true, i < 9 ? i == 1 || i == 2 || i == 4 || i == 8 : true);
		}
		assert(gn_clock_get(&host.clock, &time) && time == (uint32_t)ds3231.shown);
	}
	/* Every hour of some days and the ends of some months, set and read. */
	for (uint32_t t = 1767225600u; t < 4102444800u - 7 * 86400; t += 86400 * 5 + 3601 + rnd(9000)) {
		uint32_t time;

		assert(gn_clock_set(&host.clock, t) && ds3231.shown == t);
		ds3231_pass(rnd(100000));
		assert(gn_clock_get(&host.clock, &time) && time == (uint32_t)ds3231.shown);
	}
	/* It stood still for a while: then its time means nothing until it is set. */
	uint32_t shown = 1;

	ds3231_show(CLOCK);
	ds3231.reg[15] = 0x80;
	assert(gn_clock_get(&host.clock, &shown) && !shown);
	assert(gn_clock_set(&host.clock, CLOCK) && gn_clock_get(&host.clock, &shown) && shown == CLOCK);
	ds3231.reg[5] |= 0x80; /* the century, which is not part of the month */
	assert(gn_clock_get(&host.clock, &shown) && shown == CLOCK);
	ds3231_show(CLOCK);
	boot();
	run(1000);
	MUST_SEE("06:30");
	ds3231.gone = true;
	run(600000);
	MUST_SEE("06:40");
	boot();
	run(1000);
	assert(!panel_shows("06:4"));
	ds3231.gone = false;
	run(61000);
	MUST_SEE("06:41");
	ds3231_forget();
	boot();
	run(1000);
	assert(!panel_shows("Jan"));
	ds3231_show(CLOCK);
	ds3231.reg[15] = 0;
	boot();
	run(1000);
}

static int shown_percent(void)
{
	char line[81];
	const char *at;

	for (unsigned y = 0; y < GN_UI_HEIGHT; y++) {
		panel_line(y, line);
		at = strstr(line, "Battery ");
		if (at) {
			return atoi(at + 8 + strspn(at + 8, " "));
		}
	}
	return -1;
}

static void battery_and_button(void)
{
	int last = 100;

	cell = 4200;
	boot();
	run(2000);
	press('T');
	MUST_SEE("100%");
	/* It empties within an hour: what is shown only falls, and never jumps. */
	for (cell = 4200; cell > 3310; cell -= 2) {
		run(9000);
		const int percent = shown_percent();

		assert(percent <= last && last - percent <= 5 && percent % 5 == 0);
		assert(panel_shows("BATTERY ") == (percent <= 10));
		last = percent;
	}
	assert(last == 0 && !let_go);
	/* The cable goes in. A cell that is charged looks fuller than it is. */
	cable = true;
	for (; cell < 4200; cell += 2) {
		run(9000);
		const int percent = shown_percent();

		assert(percent >= last && percent - last <= 5);
		last = percent;
	}
	MUST_SEE("%, the cable is in");
	run(3600000);
	assert(last == 95 && !let_go); /* that it is full tells the green light */
	cable = false;
	run(2000);
	MUST_SEE("100% ");
	assert(!panel_shows("BATTERY "));
	/* A heavy load for a moment does not switch it off, and with a cable nothing does. */
	cell = 3900;
	run(60000);
	cell = 3000;
	run(3000);
	cell = 3900;
	run(60000);
	assert(!let_go);
	cable = true;
	cell = 2900;
	run(600000);
	assert(!let_go);
	cable = false;
	run(5000);
	assert(!let_go);
	run(20000);
	MUST_SEE("The battery is empty.");
	assert(let_go);
	let_go = false;
	/* No cell at all: it runs from the cable. */
	cell = 100;
	cable = true;
	boot();
	run(60000);
	press('T');
	MUST_SEE("none");
	assert(!panel_shows("BATTERY ") && !let_go);
	cable = false;
	cell = 3900;
	run(3000);
	MUST_SEE("65%");

	/* The button: short, long, and still down from switching it on. */
	button = true;
	run(1400);
	button = false;
	run(100);
	assert(!let_go);
	button = true;
	run(1600);
	MUST_SEE("when you let go of the button");
	assert(let_go);
	press('S'); /* nothing else happens any more */
	arrives(ayse, GN_MSG, 2, true, 0, "Good night");
	run(5000);
	MUST_SEE("when you let go of the button");
	let_go = false;
	boot();
	run(10000);
	assert(!let_go);
	button = false;
	run(100);
	button = true;
	run(1600);
	assert(let_go);
	button = let_go = false;
	boot();
	run(3000);
	MUST_SEE("Good night");

	/* While an endless loop runs, and while the memory chip cannot be read. */
	bad_flash = true;
	boot();
	run(1000);
	button = true;
	run(1600);
	assert(let_go);
	button = let_go = bad_flash = false;
	ds3231_show(CLOCK);
	boot();
	run(3000);
}

/* Nobody is there. */
static void display_sleeps(void)
{
	nobody = true;
	press(GN_KEY_ESCAPE);
	press(GN_KEY_ESCAPE);
	run(109000);
	assert(panel_brightness() == 3 && light);
	run(2000);
	assert(panel_brightness() == 1 && light);
	press(GN_KEY_DOWN); /* it is seen, so it does what it should */
	assert(panel_brightness() == 3);
	run(121000);
	assert(panel.asleep && !light);

	/* The first key only makes light, however long it is held. */
	report(key_for('n', &(bool){0}, &(bool){0}), true);
	run(5000);
	assert(!panel.asleep && light && panel_brightness() == 3);
	assert(!panel_shows("Write to (name"));
	report(key_for('n', &(bool){0}, &(bool){0}), false);
	run(121000);
	assert(panel.asleep);
	radio_key('n', false); /* the same with the Bluetooth keyboard */
	radio_key('n', true);
	run(100);
	assert(!panel.asleep && !panel_shows("Write to (name"));
	radio_key('n', false);
	run(100);
	MUST_SEE("Write to (name");
	radio_key(GN_KEY_ESCAPE, false);
	run(121000);
	report(key_for(GN_KEY_BRIGHTER, &(bool){0}, &(bool){0}), true);
	run(3000); /* it would repeat */
	report(key_for(GN_KEY_BRIGHTER, &(bool){0}, &(bool){0}), false);
	assert(!panel.asleep && panel_brightness() == 3);
	press(GN_KEY_BRIGHTER);
	assert(panel_brightness() == 4);
	press(GN_KEY_DARKER);
	press(GN_KEY_KEYBOARD);
	assert(!light);
	run(121000);
	assert(panel.asleep);
	press(GN_KEY_KEYBOARD);
	assert(!panel.asleep && !light);
	press(GN_KEY_KEYBOARD);
	assert(light);

	/* So does the button, and it makes dark, too. */
	button = true;
	run(20);
	button = false;
	run(200);
	assert(!panel.asleep);
	for (int i = 0; i < 4; i++) {
		button = true;
		run(150);
		button = false;
		run(300);
		assert(panel.asleep == (i % 2 == 0) && !let_go);
	}

	/* Something took long, and nobody has touched the button. */
	for (int i = 0; i < 3; i++) {
		now += 700;
		run(20);
		assert(!panel.asleep);
	}

	/* With the cable it stays longer. */
	press(GN_KEY_ESCAPE);
	cable = true;
	run(585000);
	assert(panel_brightness() == 3);
	run(16000);
	assert(panel.asleep);

	/* A letter from somebody one knows makes light for half a minute. It is not read by
	 * that, even if the conversation is on the display. */
	cable = false;
	press(GN_KEY_ESCAPE);
	press(GN_KEY_UP);
	press(GN_KEY_UP);
	press(GN_KEY_UP);
	press(GN_KEY_ENTER);
	run(121000);
	assert(panel.asleep);
	rung = 0;
	arrives(ayse, GN_MSG, 2, true, 0, "Are you awake?");
	run(3000);
	assert(panel_brightness() == 3 && light);
	MUST_SEE("Are you awake?");
	assert(rung == 1);
	MUST_SEE("1 NEW");
	run(30000);
	assert(panel.asleep && !light);
	arrives(ayse, GN_MSG, 2, true, 0, "Hello?"); /* she waits already */
	run(3000);
	assert(panel.asleep && rung == 1);
	run(600000);
	arrives(ayse, GN_MSG, 2, true, 0, "It is about the bridge.");
	run(3000);
	assert(!panel.asleep && rung == 2);
	MUST_SEE("3 NEW");
	press(GN_KEY_DOWN);
	run(100);
	assert(!panel_shows(" NEW"));

	/* Whoever has just touched a key and has her before them needs no sound. */
	run(11000);
	arrives(ayse, GN_MSG, 2, true, 0, "Now I see you.");
	run(1000);
	MUST_SEE("Now I see you.");
	assert(rung == 2);
	run(15000);
	arrives(ayse, GN_MSG, 2, true, 0, "Still there?");
	run(3000);
	assert(rung == 3);
	/* Somebody else does, but many at once ring once. */
	run(11000);
	press(GN_KEY_DOWN);
	arrives((struct gn_addr){{1, 3, 7, 81}}, GN_MSG, 2, true, 0, "Me, too");
	arrives((struct gn_addr){{1, 3, 7, 82}}, GN_MSG, 2, true, 0, "And me");
	run(3000);
	assert(rung == 4);
	run(121000);
	assert(panel.asleep);

	/* Strangers can call, but the more seldom the longer nobody answers them. */
	arrives((struct gn_addr){{9, 9, 9, 9}}, GN_BROADCAST, 2, false, 0, "Help, third floor!");
	run(5000);
	assert(!panel.asleep && rung == 5);
	run(31000);
	assert(panel.asleep);
	for (unsigned i = 1; i <= 200; i++) { /* ever new ones, once a minute */
		arrives((struct gn_addr){{9, 9, 8, (uint8_t)i}}, GN_BROADCAST, 2, false, 0, "Buy something!");
		run(60000);
	}
	assert(rung >= 8 && rung <= 9 && panel.asleep); /* after 10, 30, 70 and 150 minutes */
	/* Once somebody has been there, it begins anew: after 10 minutes, 10 more, and then 20. */
	press(GN_KEY_ESCAPE);
	rung = 0;
	for (unsigned i = 1; i <= 4; i++) {
		run(601000);
		arrives((struct gn_addr){{9, 9, 7, (uint8_t)i}}, GN_BROADCAST, 2, false, 0, "Is nobody there?");
		run(3000);
		assert(rung == (i < 3 ? i : i - 1));
	}
	run(31000);
	assert(panel.asleep);
	rung = 4;
	/* Whoever has a name here is none, whatever the radio part says. */
	press(GN_KEY_ESCAPE);
	press(GN_KEY_ESCAPE);
	press('p');
	press('a');
	write_text("1.3.9.1");
	press(GN_KEY_ENTER);
	write_text("Zeki");
	press(GN_KEY_ENTER);
	press(GN_KEY_ESCAPE);
	press(GN_KEY_ESCAPE);
	run(121000);
	assert(panel.asleep);
	arrives((struct gn_addr){{1, 3, 9, 1}}, GN_BROADCAST, 2, false, 0, "Water in the cellar");
	run(5000);
	assert(!panel.asleep && rung == 5 && m.archive.box[GN_BOX_CALLS].unread == 1);
	gn_post_live(&m.post, (struct gn_addr){{1, 3, 9, 1}}, GN_BROADCAST, GN_TRUST_PINNED, (const uint8_t *)"More!", 5);
	assert(m.archive.box[GN_BOX_CALLS].unread == 2);
	run(31000);
	assert(panel.asleep);
	press(GN_KEY_ESCAPE);
	run(100);
	/* They are somebody one can write to. */
	press(GN_KEY_DOWN);
	press(GN_KEY_ENTER);
	MUST_SEE("Calls by strangers");
	press(GN_KEY_ENTER);
	MUST_SEE("09.09.07.04");
	MUST_SEE("Enter send");
	press(GN_KEY_ESCAPE);
	press(GN_KEY_ESCAPE);
	press(GN_KEY_ESCAPE);
	press(GN_KEY_DOWN);

	/* Made dark by hand, a letter makes light only for its own time. */
	button = true;
	run(150);
	button = false;
	run(300);
	arrives((struct gn_addr){{1, 3, 7, 80}}, GN_MSG, 2, true, 0, "Good evening");
	run(3000);
	assert(!panel.asleep);
	run(30000);
	assert(panel.asleep);
	press(GN_KEY_ESCAPE);

	/* It does not wake up at first. */
	run(121000);
	assert(panel.asleep);
	panel.fault = PANEL_GONE;
	press(GN_KEY_ESCAPE);
	run(3000);
	panel_restart();
	panel.fault = PANEL_WELL;
	run(1500);
	MUST_SEE("GRIDNET  01.03.07.12");
	assert(panel_brightness() == 3);

	/* We are restarted, and it is not. */
	run(121000);
	assert(panel.asleep);
	boot();
	run(3000);
	MUST_SEE("GRIDNET  01.03.07.12");
	assert(!panel.asleep && panel_brightness() == 3);

	/* What ends it is always shown. */
	run(121000);
	assert(panel.asleep);
	button = true;
	run(1600);
	assert(let_go && panel_brightness() == 3);
	MUST_SEE("when you let go of the button");
	button = let_go = false;
	boot();
	run(125000);
	assert(panel.asleep);
	cell = 3000;
	run(25000);
	assert(let_go && panel_brightness() == 3);
	MUST_SEE("The battery is empty.");
	let_go = false;
	cell = 3900;
	ds3231_show(CLOCK);
	boot();
	run(3000);
	nobody = false;
}

static void radio_hangs(void)
{
	int64_t longest = 0;

	run(20000);
	pulls = 0;
	esp.deaf = true;
	arrives(ayse, GN_MSG, 2, true, 0, "Still there?");
	comes_back_after = 1; /* nobody touches a key */
	run(60000);
	assert(pulls == 1 && !esp.deaf && !pulled);
	assert(!panel_shows("RADIO DOES NOT ANSWER"));
	MUST_SEE("Still there?");

	/* It is broken. Then it is not restarted so often that it never comes up. */
	esp.deaf = true;
	pulls = 0;
	arrives(ayse, GN_MSG, 2, true, 0, "And now?");
	boot();
	for (int i = 0; i < 3600; i++) {
		run(1000);
		if (pulls > 1 && now - pulled_at < 1000) {
			assert(pulled_at - pulled_before >= 10000 && pulled_at - pulled_before + 100 >= longest);
			longest = pulled_at - pulled_before;
		}
	}
	MUST_SEE("RADIO DOES NOT ANSWER");
	assert(pulls >= 6 && pulls < 20 && longest < 700000);
	esp.deaf = false;
	run(60000);
	assert(!panel_shows("RADIO DOES NOT ANSWER"));
	MUST_SEE("And now?");

	/* Its firmware is of another version: restarting does not help, updating does. */
	pulls = 0;
	wire_version = GN_WIRE_VERSION + 1;
	boot();
	run(100000);
	MUST_SEE("RADIO DOES NOT ANSWER");
	assert(!pulls);
	wire_version = GN_WIRE_VERSION;
	run(20000);
	assert(!panel_shows("RADIO DOES NOT ANSWER"));
}

static void display_fails(void)
{
	static const enum panel_fault faults[] = {PANEL_RESTARTED, PANEL_GONE, PANEL_DEAD, PANEL_HANGS};

	for (unsigned i = 0; i < 4; i++) {
		if (faults[i] == PANEL_RESTARTED) {
			panel_restart();
		}
		panel.fault = faults[i];
		run(5000);
		panel.fault = PANEL_WELL;
		run(1500);
		MUST_SEE("And now?");
		assert(panel_brightness() == 3);
	}
	/* It is not there at the start. */
	panel.fault = PANEL_GONE;
	boot();
	run(3000);
	panel.fault = PANEL_WELL;
	run(1500);
	MUST_SEE("And now?");
}

static void flash_fails(void)
{
	bad_flash = true;
	boot();
	MUST_SEE("cannot be read");
	run(1000);
	arrives(ayse, GN_MSG, 2, true, 0, "Hello?");
	press(GN_KEY_ENTER);
	write_text("xyzeras e erasr easeras");
	press(GN_KEY_KEYBOARD);
	run(100000);
	MUST_SEE("cannot be read");
	assert(!erased && !light);
	panel_restart();
	panel.fault = PANEL_RESTARTED;
	run(1500);
	MUST_SEE("cannot be read");
	bad_flash = false;
	press(GN_KEY_ENTER);
	run(3000);
	MUST_SEE("Hello?");
	MUST_SEE("07:");
	assert(!erased && !panel_shows("cannot be read"));

	bad_flash = true;
	boot();
	write_text("eerase");
	assert(erased == 1);
	run(3000);
	assert(!panel_shows("cannot be read"));
	MUST_SEE("Press N to write to somebody");

	/* The files are damaged, though the chip is not. */
	arrives(ayse, GN_MSG, 2, true, 0, "Once more.");
	run(3000);
	boot();
	damaged = true;
	boot();
	run(1000);
	MUST_SEE("cannot be read");
	damaged = false;
	press(GN_KEY_ENTER);
	run(1000);
	MUST_SEE("Once more.");
}

/* Everything at random, and all of it breaks now and then. */
static void monkey(unsigned rounds)
{
	unsigned sent = 0;

	esp.all_answer = true;
	for (unsigned i = 0; i < rounds; i++) {
		const unsigned key = rnd(64);

		if (rnd(8) == 0) {
			write_text(rnd(2) ? "1.3.7.15" : "some words, and more");
		}
		report(key, true);
		run(rnd(20) ? rnd(60) : rnd(3000));
		if (rnd(10)) {
			report(key, false);
		}
		if (rnd(10) == 0) {
			char text[GN_LETTER_MAX + 1];

			snprintf(text, sizeof(text), "Number %u %.*s", ++sent, (int)rnd(200),
				 "abcdefghi jklmnopqrstuvw xyz abcdefghi jklmnopqrstuvw xyz abcdefghi jklmnopqrstuvw xyz "
				 "abcdefghi jklmnopqrstuvw xyz abcdefghi jklmnopqrstuvw xyz abcdefghi jklmnopqrstuvw xyz abcde");
			text[GN_LETTER_MAX] = 0;
			arrives((struct gn_addr){{2, 1, 1, (uint8_t)(1 + rnd(30))}}, GN_MSG, 2, rnd(2), 0, text);
		}
		if (rnd(20) == 0) {
			radio_key(rnd(2) ? rnd(0x200) : 0xF700 + rnd(10), rnd(4) == 0);
		}
		if (rnd(30) == 0) {
			for (unsigned k = rnd(400); k; k--) {
				gn_machine_radio(&m, (uint8_t)rnd(256), now);
				gn_machine_keyboard(&m, (uint8_t)rnd(256), now);
			}
		}
		if (rnd(100) == 0) {
			esp.deaf = true;
			comes_back_after = 1 + rnd(3);
		}
		if (rnd(50) == 0) {
			panel.fault = (enum panel_fault)(1 + rnd(4));
			if (panel.fault == PANEL_RESTARTED) {
				panel_restart();
			}
		} else if (rnd(10) == 0 && panel.fault != PANEL_RESTARTED) {
			panel.fault = PANEL_WELL;
		}
		if (rnd(50) == 0) {
			ds3231.gone = rnd(3) == 0;
		}
		if (rnd(40) == 0) { /* the power fails, mostly while something is stored */
			disk.cut = 1 + (long)rnd(20);
			run(rnd(3000));
			off = true;
			bad_flash = rnd(4) == 0;
			boot();
			if (bad_flash) {
				run(rnd(3000));
				bad_flash = false;
				while (!m.works) {
					press(GN_KEY_ENTER);
				}
			}
		}
	}
	panel.fault = panel.fault == PANEL_RESTARTED ? panel.fault : PANEL_WELL; /* that one ends with the next start */
	ds3231.gone = esp.deaf = false;
	run(150000);
	assert(m.works && !esp.mails && !m.archive.unsent && !m.ui.silent && !pulled);

	/* The display shows what it would if all was drawn anew. */
	static uint8_t before[480][800];

	for (unsigned i = 0; i < 5; i++) {
		press(GN_KEY_ESCAPE);
	}
	run(300);
	memcpy(before, panel.dot, sizeof(before));
	gn_ui_redraw(&m.ui);
	run(100);
	assert(!memcmp(before, panel.dot, sizeof(before)));
}

int main(void)
{
	disk_clear(&disk);
	disk.cut = -1;
	first_start();
	a_letter();
	time_goes_on();
	battery_and_button();
	display_sleeps();
	radio_hangs();
	display_fails();
	flash_fails();
	nobody = true;
	for (state = 1; state <= 5;) {
		const uint32_t seed = state;

		monkey(2500);
		state = seed + 1;
	}
	disk_clear(&disk);
	printf("%u.%u hours, %u bytes of RAM\n", (unsigned)(now / 3600000), (unsigned)(now / 360000 % 10), (unsigned)sizeof(m));
	return 0;
}
