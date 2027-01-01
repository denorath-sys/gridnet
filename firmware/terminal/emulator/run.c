/* SPDX-License-Identifier: GPL-3.0-only */
/* Runs the Terminal's firmware, the very file that goes into the chip, on an emulated Main
 * Board (chip.h, parts.h), with the stand-ins of firmware/tests for the display, the clock,
 * the ESP32-C3 and the keyboard. See run.sh.
 *
 *     run <directory of build.sh> use [<directory for pictures>]
 *     run <directory> full <letters>                from each of 80 people, up to 128
 *     run <directory> update <seed> <how many> [<directory for pictures>]
 *                                                    the bootloader; the power fails so often while it installs
 *     run <directory> cuts <seed> <how many>        the power fails at any time */
#undef NDEBUG
#include <assert.h>

#include "ds3231.h"
#include "esp32.h"
#include "keys.h"
#include "ra8875.h"
#include "text.h"

#include "chip.h"

#define CLOCK 1798093800u /* Thu 24 Dec 2026 06:30 */

static uint32_t state = 1;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

/* ---------------------------------- board --------------------------------- */

static struct {
	bool selected[4]; /* flash, memory, card, display */
	bool radio_off, light;
	uint64_t radio_off_at;
	unsigned radio_pulls;
	uint8_t out[128];
	unsigned out_len;
	bool fast;
	uint64_t panel_at;
	unsigned cell;		   /* millivolts */
	bool cable, button, off; /* off: the 5 V have been let go */
} board = {.cell = 3900};

/* What the resistors at PA3 and PB0 leave of it. */
static unsigned board_millivolts(unsigned channel)
{
	if (channel != 3) {
		fail("nothing is at channel %u", channel);
	}
	return board.cell / 2;
}

static bool board_input(unsigned port, unsigned pin, bool otherwise)
{
	const bool cable = port == 1 && pin == 0;

	if (!cable && !(port == 0 && pin == 11)) {
		return otherwise;
	}
	if (pin_mode(port, pin) != 4) {
		return false; /* read by the way, with a whole port */
	}
	return cable ? board.cable : board.button;
}

static void panel_time(void)
{
	const unsigned ms = (unsigned)((cycles - board.panel_at) / MS);

	panel_wait(NULL, ms);
	board.panel_at += ms * MS;
}

static bool open_drain(unsigned pin)
{
	const unsigned mode = pin_mode(1, pin);

	if ((mode & 3) && (mode & 12) != 4) {
		fail("PB%u may only be pulled low", pin);
	}
	return pin_high(1, pin);
}

static const char *shots, *firmware;

/* What the loudspeaker got: the converter behind R13 and C3, C31 and R16, and the amplifier. */
static struct {
	bool on;
	double filtered, middle, last, loudest, step; /* volts at the input; the largest jump within 1/44100 s */
	int16_t wave[44100 * 3];
	unsigned len;
	uint64_t at, rang;
	double seconds;
	unsigned zeros; /* how often it passed zero, upwards */
} heard;

static bool amplifier_on(void)
{
	return (pin_mode(0, 8) & 3) && pin_high(0, 8);
}

static void board_sound(unsigned value, uint32_t takes)
{
	const double volts = (value < 250 ? 250 : value > 3850 ? 3850 : value) * 3.3 / 4096;

	/* 27 steps or so for each sample; both filters are slow against that. */
	for (uint32_t i = 0; i < takes; i += 128) {
		const double dt = 128 / 108e6;

		heard.filtered += (volts - heard.filtered) * dt / (1000 * 100e-9);
		heard.middle += (heard.filtered - heard.middle) * dt / (61000 * 100e-9);
	}
	const double now = amplifier_on() ? heard.filtered - heard.middle : 0;

	if (amplifier_on()) {
		heard.zeros += now >= 0 && heard.last < 0;
		heard.seconds += takes / 108e6;
		heard.loudest = now > heard.loudest ? now : heard.loudest;
		heard.step = now - heard.last > heard.step ? now - heard.last : heard.last - now > heard.step ? heard.last - now : heard.step;
	}
	heard.last = now;
	for (; heard.at < cycles + takes; heard.at += 108000000 / 44100) {
		if (heard.at + takes < cycles) {
			heard.at = cycles;
		}
		if (heard.len < sizeof(heard.wave) / 2) {
			heard.wave[heard.len++] = (int16_t)(now * 20000);
		}
	}
}

static void write_wave(const char *name)
{
	char path[300];
	const uint32_t bytes = heard.len * 2;
	const uint32_t head[11] = {0x46464952, bytes + 36, 0x45564157, 0x20746D66, 16, 0x10001, 44100, 88200, 0x100002, 0x61746164, bytes};
	FILE *f;

	if (!shots) {
		return;
	}
	snprintf(path, sizeof(path), "%s/%s.wav", shots, name);
	f = fopen(path, "wb");
	assert(f && fwrite(head, sizeof(head), 1, f) == 1 && fwrite(heard.wave, 1, bytes, f) == bytes);
	fclose(f);
}

static void board_pins(void)
{
	for (unsigned i = 0; i < 4; i++) {
		const bool selected = i < 3 ? !pin_high(0, i) : !pin_high(1, 12);

		if (selected && !board.selected[i]) {
			board.out_len = 0;
			flash.n = i == 0 ? 0 : flash.n;
			sram.n = i == 1 ? 0 : sram.n;
		} else if (!selected && board.selected[i]) {
			if (cycles < chip.spi[i == 3].ready_at) {
				fail("chip %u is let go in the middle of a byte", i);
			}
			if (i == 0) {
				flash_released();
			} else if (i == 3 && board.out_len && board.out[0] < 0x90 && board.out[0] != 0x40) {
				panel_write(NULL, board.fast, board.out, board.out_len);
			}
		}
		board.selected[i] = selected;
	}
	const bool driven = pin_mode(1, 1) & 3, held = driven && !pin_high(1, 1);

	if (held != panel.held) {
		panel_time();
		if (!driven) {
			panel.held = false; /* we have been reset ourselves */
		} else {
			panel_reset(NULL, held);
		}
	}
	if (open_drain(6) != ds3231.scl || open_drain(7) != ds3231.sda) {
		ds3231_wires(NULL, open_drain(6), open_drain(7));
	}
	if (!open_drain(9)) {
		fail("the ESP32-C3 is put into its loader");
	}
	const bool off = !open_drain(8);

	if (off && !board.radio_off) {
		board.radio_off_at = cycles;
		board.radio_pulls++;
	} else if (!off && board.radio_off) {
		if (cycles - board.radio_off_at < 10 * MS) {
			fail("the ESP32-C3 is reset for too short a time");
		}
		esp.deaf = false;
		esp.line.len = 0;
	}
	board.radio_off = off;
	if (amplifier_on() && !(chip.sound.timer & 1)) {
		fail("the loudspeaker is on without a sound");
	}
	if (amplifier_on() && !heard.on) {
		heard.rang++;
	}
	heard.on = amplifier_on();
	board.light = (pin_mode(1, 5) & 3) && pin_high(1, 5);
	if (!pin_high(0, 12) && pin_mode(0, 12) & 3) {
		if ((pin_mode(0, 12) & 12) != 4) {
			fail("PA12 may only be pulled low");
		}
		board.off = !board.button; /* it holds the 5 V up */
	}
}

static uint8_t board_display(uint8_t out, uint32_t hz, unsigned mode)
{
	if (!board.selected[3]) {
		fail("the display gets a byte without being selected");
	}
	if (mode != 3) {
		fail("the display needs SPI mode 3");
	}
	panel_time();
	board.fast = hz > 6600000;
	if (hz > 20000000) {
		fail("the display gets its bytes too fast");
	}
	if (board.out_len == sizeof(board.out)) {
		fail("too long for the display");
	}
	board.out[board.out_len++] = out;
	if (board.out_len == 2 && (board.out[0] == 0xC0 || board.out[0] == 0x40)) {
		if (hz > 10000000) {
			fail("the display is read too fast");
		}
		return panel_read(NULL, board.out[0]);
	}
	return 0xFF;
}

/* ------------------------------- the ESP32-C3 ----------------------------- */

/* As long as it is not spoken to it sleeps, in every state: it cannot sleep more than that. */
#define RADIO_AWAKE (200 * MS)

static struct {
	uint64_t until, from; /* it hears */
	unsigned edges;
	unsigned long missed, woken;
	uint64_t awake;
} radio;

static void radio_stirs(void)
{
	const uint64_t since = radio.until > cycles ? radio.until - RADIO_AWAKE : cycles;

	radio.awake += cycles - since;
	radio.until = cycles + RADIO_AWAKE;
}

static bool radio_hears(uint8_t byte)
{
	if (cycles >= radio.until) {
		radio.awake += radio.until ? RADIO_AWAKE : 0;
		radio.until = 0;
		for (unsigned i = 0; i < 9; i++) { /* with the start bit in front and the stop bit behind */
			const unsigned line = byte << 1 | 0x200;

			radio.edges += !(line >> i & 1) && line >> (i + 1) & 1;
		}
		if (radio.edges < 3) {
			radio.missed++;
			return false;
		}
		radio.edges = 0;
		radio.woken++;
		radio.from = cycles + 3 * MS + rnd(4 * MS);
		radio.until = radio.from + RADIO_AWAKE;
	}
	if (cycles < radio.from) {
		radio.missed += byte != 0;
		return false;
	}
	radio_stirs();
	return true;
}

static void radio_sends(void *ctx, const uint8_t *data, size_t len)
{
	(void)ctx;
	radio_stirs();
	while (len-- && !board.radio_off) {
		uart_send_in(0, *data++);
	}
}

static uint8_t asked[GN_WIRE_MAX + 3];
static size_t asked_len;
static uint64_t answers_at;

static void radio_gets(uint8_t byte)
{
	const size_t got = radio_hears(byte) ? gn_line_push(&esp.line, byte) : 0;

	if (got && !esp.deaf && !board.radio_off) {
		memcpy(asked, esp.line.buf, got);
		asked_len = got;
		answers_at = cycles + 2 * MS + rnd(20 * MS);
	}
}

static void board_tick(void)
{
	static unsigned ms;

	if (++ms % 1000 == 0) {
		ds3231_pass(1);
		if (!board.radio_off) {
			radio_news();
		}
	}
	if (asked_len && cycles >= answers_at) {
		const size_t len = asked_len;

		asked_len = 0;
		radio_answers(asked, len);
	}
}

/* --------------------------------- somebody ------------------------------- */

static void run(unsigned ms)
{
	run_until(cycles + ms * MS);
}

static void report(unsigned key, bool down)
{
	const uint8_t first = (uint8_t)(0x80 | (down ? 0x40 : 0) | key);

	uart_send_in(1, first);
	uart_send_in(1, (uint8_t)~first);
}

static void press(uint32_t c)
{
	bool shift, fn;
	const unsigned key = key_for(c, &shift, &fn);

	if (shift || fn) {
		report(shift ? KEY_SHIFT : KEY_FN, true);
	}
	report(key, true);
	run(40);
	report(key, false);
	if (shift || fn) {
		report(shift ? KEY_SHIFT : KEY_FN, false);
	}
	run(40);
}

static void write_text(const char *text)
{
	while (*text) {
		press((uint8_t)*text++);
	}
}

static void show(void)
{
	char line[81];

	for (unsigned y = 0; y < GN_UI_HEIGHT; y++) {
		panel_line(y, line);
		printf("|%s|\n", line);
	}
}

/* Milliseconds until it is there. */
static unsigned wait_for(const char *text, unsigned most, int at)
{
	const uint64_t from = cycles;

	while (!panel_shows(text)) {
		if (cycles - from > most * MS) {
			show();
			fail("line %d: \"%s\" is not on the display", at, text);
		}
		run(10);
	}
	run(30); /* and the rest of the screen */
	return (unsigned)((cycles - from) / MS) - 30;
}
#define WAIT_FOR(text, most) wait_for(text, most, __LINE__)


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
	fwrite(panel.dot, 1, sizeof(panel.dot), f);
	fclose(f);
}

static void costs(const char *what, unsigned ms)
{
	printf("  %-44s %5u ms\n", what, ms);
}

static void off_and_on(void)
{
	panel_restart();
	panel.fault = PANEL_RESTARTED;
	esp.line.len = 0;
	asked_len = 0;
	power_up();
}

/* As they are sold, with our file for the bootloader on it if there is one. Returns the
 * directory for applications. */
static uint32_t card(const uint8_t *update, uint32_t size)
{
	sd_format(80000, 2048, true, 1);
	sd_power_up();
	fat.scattered = true;
	if (update) {
		sd_put(0, "GRIDNET BIN", update, size);
	}
	return sd_directory("APPS       ");
}

static void sd_text(uint32_t directory, const char *name, const char *text)
{
	sd_put(directory, name, text, (uint32_t)strlen(text));
}

static void use(void)
{
	uint64_t slept, from;

	board.radio_pulls = 0;
	costs("the first start, with an empty flash chip", WAIT_FOR("Welcome.", 5000));
	run(1500);
	write_text("1.3.7.12");
	press(GN_KEY_ENTER);
	WAIT_FOR("GRIDNET  01.03.07.12", 5000);
	press('T');
	write_text("2026-12-24 06:30");
	press(GN_KEY_ENTER);
	WAIT_FOR("Thu 24 Dec  06:30", 2000);
	assert(ds3231.shown / 60 == CLOCK / 60);
	press(GN_KEY_ESCAPE);
	WAIT_FOR("Press N to write", 1000);

	arrives(ayse, GN_MSG, 2, true, 0, "Is the bridge open? We would come over with the pump this afternoon.");
	costs("a message, from the radio to the display", WAIT_FOR("1 NEW", 5000));
	press('P');
	press('A');
	write_text("1.3.7.15");
	press(GN_KEY_ENTER);
	write_text("Ayse");
	press(GN_KEY_ENTER);
	WAIT_FOR("Ayse", 1000);
	press(GN_KEY_ESCAPE);
	press(GN_KEY_ESCAPE);
	shot("messages");
	press(GN_KEY_ENTER);
	costs("opening a conversation", WAIT_FOR("Is the bridge open?", 3000) + 80);
	write_text("Yes, until nine. Bring the long hose, too!");
	press(GN_KEY_ENTER);
	WAIT_FOR("06:3", 5000);
	run(4000);
	shot("conversation");
	assert(!esp.mails);

	/* The radio hangs, and nobody touches a key. */
	esp.deaf = true;
	run(45000);
	assert(board.radio_pulls == 1 && !esp.deaf);
	run(3000);
	assert(!panel_shows("DOES NOT ANSWER"));

	/* The display restarts, and the keys get dark. */
	panel_restart();
	panel.fault = PANEL_RESTARTED;
	costs("the display is back after a loss of power", WAIT_FOR("Is the bridge open?", 5000));
	assert(board.light);
	press(GN_KEY_KEYBOARD);
	assert(!board.light);
	press(GN_KEY_KEYBOARD);

	/* An application from the card. */
	press(GN_KEY_ESCAPE);
	press('A');
	WAIT_FOR("Applications", 2000);
	press('C');
	run(3000);
	assert(!panel_shows("HELLO"));
	const uint32_t apps = card(NULL, 0);

	sd_text(apps, "SHOP    FTH",
	       ": TITLE\n  30 1 S\" \342\225\224\342\225\220\342\225\220\342\225\220 CORNER SHOP \342\225\220\342\225\220\342\225\220\342\225\227\" WRITE ;\n"
	       ": ORDERS S\" ORDERS\" ;\n"
	       ": ADD DUP LINES SWAP PUT-LINE ;\n"
	       ": SHOW ORDERS LINES 0 DO 4 I 6 + I ORDERS GET-LINE WRITE LOOP ;\n"
	       ": TAKE GET-MSG DUP S\"  wants \" JOIN ROT JOIN ORDERS ADD\n"
	       "  SHOW S\" Thank you\" SWAP SEND-MSG ;\n"
	       ": MAIN PAGE TITLE SHOW BEGIN MSG? IF TAKE THEN 200 WAIT AGAIN ;\n"
	       "MAIN\n");
	/* It fills the memory chip, reads it back, and then never stops. */
	sd_text(apps, "MEMORY  FTH",
	       "VARIABLE M 10000 ALLOT\n"
	       ": RUN 10000 0 DO I 7 * M I + ! LOOP\n"
	       "  0 10000 0 DO M I + @ I 7 * = IF 1 + THEN LOOP . .\" cells are right\" ;\n"
	       "RUN : EVER BEGIN AGAIN ; EVER\n");
	press('C');
	WAIT_FOR("MEMORY", 3000);
	press(GN_KEY_ENTER);
	run(1500);
	press('C');
	run(1000);
	press(GN_KEY_DOWN);
	press(GN_KEY_ENTER);
	run(1500);
	WAIT_FOR("MEMORY", 100);
	press(GN_KEY_DOWN);
	press(GN_KEY_ENTER);
	WAIT_FOR("CORNER SHOP", 2000);
	arrives(ayse, GN_APP_DATA, GN_TRUST_PINNED, true, 0, "SHOPxxxx2 bread");
	memset(esp.mail[esp.mails - 1].text + 4, 0, 4);
	costs("a message, from the radio to an application", WAIT_FOR("01.03.07.15 wants 2 bread", 5000));
	shot("application");
	press(GN_KEY_ESCAPE);
	press(GN_KEY_UP);
	press(GN_KEY_ENTER);
	press('Y');
	costs("writing and reading 10000 cells in Forth", WAIT_FOR("10000cells are right", 30000));
	/* While it computes, messages arrive and keys work. */
	for (unsigned i = 0; i < 40; i++) {
		char text[200];

		snprintf(text, sizeof(text), "Number %u, and some more words, so that it is as long as people write them.", i);
		arrives((struct gn_addr){{1, 3, (uint8_t)(1 + i % 5), 7}}, GN_MSG, 2, true, 0, text);
	}
	from = cycles;
	while (esp.mails) {
		run(100);
		assert(cycles - from < 60000 * MS);
	}
	printf("  %-44s %5u ms each\n", "40 messages beside an application", (unsigned)((cycles - from) / MS / 40));
	press(GN_KEY_ESCAPE);
	WAIT_FOR("Applications", 1000);
	press('S');
	press(GN_KEY_ESCAPE);
	WAIT_FOR("40 NEW", 2000);
	press(GN_KEY_LIGHT);
	run(300);
	shot("by-day");
	press(GN_KEY_LIGHT);

	run(10000);
	slept = chip.slept;
	from = cycles;
	run(20000);
	printf("  with nothing to do it sleeps %.1f %% of the time\n", 100.0 * (double)(chip.slept - slept) / (double)(cycles - from));

	/* Nobody is there. */
	press(GN_KEY_DOWN);
	run(105000);
	assert(panel_brightness() == 3 && !panel.asleep);
	run(8000);
	assert(panel_brightness() == 1);
	run(10000);
	assert(panel.asleep && !board.light);
	slept = chip.slept_slowly;
	from = cycles;
	radio_stirs();
	radio.awake = 0;
	radio.woken = 0;

	run(300000);
	printf("  with the display dark it sleeps %.1f %% of the time at 8 MHz\n",
	       100.0 * (double)(chip.slept_slowly - slept) / (double)(cycles - from));
	assert(radio.woken >= 9 && radio.woken <= 11); /* it asks every 30 s, and has not lost the time */
	printf("  and keeps the ESP32-C3 awake for %.1f %% of the time\n", 100.0 * (double)radio.awake / (double)(cycles - from));
	report(key_for('n', &(bool){0}, &(bool){0}), true);
	from = cycles;
	while (panel.asleep) {
		run(1);
		assert(cycles - from < 1000 * MS);
	}
	run(20);
	WAIT_FOR("Ayse", 2000);
	costs("a key, until the display is back", (unsigned)((cycles - from) / MS));
	report(key_for('n', &(bool){0}, &(bool){0}), false);
	assert(board.light && panel_brightness() == 3 && !panel_shows("To whom"));
	board.button = true;
	run(150);
	board.button = false;
	run(300);
	assert(panel.asleep && !board.light && !board.off);
	memset(&heard, 0, sizeof(heard));
	arrives(ayse, GN_MSG, 2, true, 0, "Good evening!");
	costs("a letter, until the display is back and shows it", WAIT_FOR("Good evening!", 5000));
	run(1000);
	printf("  it rings for %.2f s; %u waves, up to %.2f V at the amplifier, jumps of up to %.2f V\n", heard.seconds, heard.zeros,
	       heard.loudest, heard.step);
	fflush(stdout);
	assert(heard.rang == 1 && !heard.on && heard.zeros > 400 && heard.zeros < 540 && heard.loudest > 0.3 && heard.loudest < 0.5);
	assert(heard.step < 0.1);
	write_wave("message");
	run(34000);
	assert(panel.asleep);

	/* The loudest, as the user hears it when they choose it. */
	press(GN_KEY_ESCAPE);
	press(GN_KEY_ESCAPE);
	press('T');
	memset(&heard, 0, sizeof(heard));
	press('S');
	run(1000);
	assert(heard.rang == 1 && heard.loudest > 1 && heard.loudest < 1.5 && panel_shows("loud"));
	press('S');
	run(1000);
	assert(heard.rang == 1);
	press('S');
	press('S');
	run(1000);
	assert(heard.rang == 2 && panel_shows("medium"));
	press(GN_KEY_ESCAPE);
	board.button = true;
	run(150);
	board.button = false;
	run(300);
	assert(panel.asleep);

	/* A keyboard through Bluetooth: it wakes the display as the built-in one does, and then types. */
	press(GN_KEY_ESCAPE);
	press('T');
	press('B');
	WAIT_FOR("There is none.", 1000);
	press('S');
	run(100);
	esp.found = 3;
	esp.news |= GN_NEWS_KEYS;
	WAIT_FOR("Keyboard 3", 3000);
	press(GN_KEY_ENTER);
	WAIT_FOR("040718", 3000);
	shot("bluetooth");
	esp.keys_step = GN_KEYS_HERE;
	esp.found = 0;
	esp.news |= GN_NEWS_KEYS;
	WAIT_FOR("It is connected.", 3000);
	radio_key('f', false);
	costs("a key, from Bluetooth to the display", WAIT_FOR("Forget this keyboard?", 1000));
	radio_key('n', false);
	radio_key(GN_KEY_ESCAPE, false);
	radio_key(GN_KEY_ESCAPE, false);
	WAIT_FOR("N write  E to all", 1000);
	board.button = true;
	run(150);
	board.button = false;
	run(5000);
	assert(panel.asleep);
	radio_key('n', false);
	from = cycles;
	while (panel.asleep) {
		run(1);
		assert((cycles - from) / MS < 1000);
	}
	costs("a dark display, until it is light again", (unsigned)((cycles - from) / MS));
	run(300);
	WAIT_FOR("N write  E to all", 1000); /* that key did nothing else */
	board.button = true;
	run(150);
	board.button = false;
	run(300);
	assert(panel.asleep);

	/* Keys and letters at any moment of a nap. */
	press(GN_KEY_ESCAPE);
	for (unsigned i = 0; i < 26 /* as many people as fit on the screen */; i++) {
		if (!panel.asleep) {
			run(1000); /* a short press while it stores something goes unnoticed */
			assert(!esp.mails);
			board.button = true;
			run(60 + rnd(40));
			board.button = false;
			run(200);
		}
		assert(panel.asleep);
		run(rnd(400));
		run_until(cycles + rnd(100 * MS));
		if (i % 2) {
			char text[20];

			snprintf(text, sizeof(text), "Letter %u", i);
			arrives((struct gn_addr){{1, 4, (uint8_t)i, 1}}, GN_MSG, 2, true, 0, text);
			WAIT_FOR(text, 5000);
		} else {
			press(GN_KEY_ESCAPE);
			run(200);
		}
		assert(!panel.asleep);
	}

	/* A byte was lost just after the status had been read: only the mark of it is left. */
	for (unsigned i = 0; i < 2; i++) {
		chip.uart[i].overrun = true;
		chip.uart[i].told = false;
		run(100);
		assert(!chip.uart[i].overrun);
	}

	/* At a computer the ESP32-C3 has to stay awake. */
	run(121000);
	assert(panel.asleep);
	board.cable = true;
	run(2000);
	from = cycles;
	radio_stirs();
	radio.awake = 0;
	run(20000);
	radio_stirs();
	assert(radio.awake > (cycles - from) / 100 * 99);
	board.cable = false;
	press(GN_KEY_ESCAPE);
	run(2000);

	/* Switched off and on. */
	from = cycles;
	off_and_on();
	costs("a start", WAIT_FOR("GRIDNET  01.03.07.12", 5000));
	WAIT_FOR("Ayse", 2000);
	WAIT_FOR("Thu 24 Dec  06:", 100);

	/* The battery, the cable and the button. */
	board.cell = 3620;
	WAIT_FOR("BATTERY 10%", 30000);
	board.cable = true;
	board.cell = 3990;
	WAIT_FOR("Thu 24 Dec", 5000);
	press('T');
	WAIT_FOR("%, the cable is in", 2000);
	shot("battery");
	press(GN_KEY_ESCAPE);
	board.cable = false;
	board.button = true;
	run(1000);
	board.button = false;
	run(1000);
	assert(!board.off);
	board.button = true;
	costs("until the button switches it off", WAIT_FOR("when you let go", 3000));
	run(5000);
	assert(!board.off && !chip.resets_by_dog);
	board.button = false;
	run(50);
	assert(board.off);
	/* The press that switches it on does not switch it off. */
	board.off = false;
	board.button = true;
	off_and_on();
	run(5000);
	board.button = false;
	WAIT_FOR("Ayse", 5000);
	assert(!panel_shows("let go"));
	board.cell = 3240;
	WAIT_FOR("The battery is empty.", 60000);
	run(1000);
	assert(!board.off);
	run(3000);
	assert(board.off && !chip.resets_by_dog);
	board.cell = 3900;
	board.off = false;
	off_and_on();
	WAIT_FOR("Ayse", 5000);

	/* The flash chip has no contact: nothing is lost by that. */
	flash.dead = true;
	off_and_on();
	WAIT_FOR("cannot be read", 5000);
	shot("no-memory");
	press(GN_KEY_ENTER);
	run(2000);
	WAIT_FOR("cannot be read", 0);
	flash.dead = false;
	press(GN_KEY_ENTER);
	WAIT_FOR("Ayse", 5000);

	/* It loses contact while it is in use. */
	flash.dead = true;
	arrives(ayse, GN_MSG, 2, true, 0, "Are you still there?");
	costs("noticing that the flash chip has gone", WAIT_FOR("does not take anything", 20000));
	flash.dead = false;
	WAIT_FOR("Are you still there?", 70000); /* it tries once in a minute */
	run(1000);
	assert(!esp.mails && !chip.resets_by_dog);

	/* The program hangs: an endless loop, wherever it is. */
	memset(&chip.op, 0, sizeof(chip.op));
	memcpy(chip.rom + (chip.pc - 0x08000000), "\x01\xA0", 2);
	from = cycles;
	while (!chip.resets_by_dog) {
		run(10);
		assert(cycles - from < 20000 * MS);
	}
	costs("until the watchdog ends an endless loop", (unsigned)((cycles - from) / MS));
	load_firmware(firmware);
	memset(&chip.op, 0, sizeof(chip.op));
	chip.resets_by_dog = 0;
	reset();
	WAIT_FOR("Are you still there?", 5000);
}

/* Somewhere in what it does, and mostly while the flash chip is at work. */
static void cut(void)
{
	run(rnd(1500));
	if (rnd(4)) {
		const uint64_t end = cycles + 2000 * MS;

		while (cycles >= flash.busy_until && cycles < end) {
			run_until(cycles + 1000);
		}
		if (cycles < flash.busy_until) {
			run_until(cycles + rnd((uint32_t)(flash.busy_until - cycles)));
		}
	}
	off_and_on();
}

static void cuts(unsigned rounds)
{
	unsigned sent = 0, erased = 0;
	char text[100];

	for (unsigned i = rnd(4); i; i--) {
		cut(); /* on the very first start: it may be about to prepare the chip */
	}
	for (;;) {
		run(3000);
		if (!panel_shows("cannot be read")) {
			break;
		}
		write_text("erase");
		erased++;
	}
	WAIT_FOR("Welcome.", 5000);
	write_text("1.3.7.12");
	press(GN_KEY_ENTER);
	WAIT_FOR("GRIDNET  01.03.07.12", 5000);
	press(GN_KEY_ESCAPE);
	for (unsigned i = 0; i < rounds; i++) {
		for (unsigned n = 1 + rnd(3); n && sent < 99; n--) {
			snprintf(text, sizeof(text), "Number %u, with a few more words behind it.", ++sent);
			arrives((struct gn_addr){{1, 3, 1, (uint8_t)(1 + rnd(5))}}, GN_MSG, 2, true, 0, text);
		}
		cut();
		WAIT_FOR("GRIDNET  01.03.07.12", 8000);
		if (panel_shows("cannot be read")) {
			fail("the files are lost after cut %u", i);
		}
	}
	run(1000);
	while (esp.mails) {
		run(100);
	}
	run(3000);
	snprintf(text, sizeof(text), " %u NEW ", sent);
	if (!panel_shows(text)) {
		show();
		fail("of %u messages some are missing, or there twice", sent);
	}
	printf("  %u cuts, all of %u messages are there once; at the first start %u had to erase the chip\n", rounds, sent, erased);
}

/* How long everything takes with 80 people, for whom there is room, and so many letters from each. */
static void full(unsigned letters)
{
	char text[GN_LETTER_MAX + 1];
	uint64_t from;

	WAIT_FOR("Welcome.", 5000);
	write_text("1.3.7.12");
	press(GN_KEY_ENTER);
	WAIT_FOR("GRIDNET  01.03.07.12", 5000);
	press(GN_KEY_ESCAPE);
	for (unsigned i = 0; i < letters; i++) {
		for (unsigned k = 0; k < 80; k++) {
			while (esp.mails > 30) {
				run(100);
			}
			memset(text, 'a' + (int)(k % 26), 150);
			snprintf(text + 150, 50, " %u from %u", i, k);
			arrives((struct gn_addr){{1, 3, 1, (uint8_t)(1 + k)}}, GN_MSG, 2, true, 0, text);
		}
	}
	while (esp.mails) {
		run(100);
	}
	run(3000);
	printf("  80 people with %u letters each:\n", letters);
	printf("  the longest turn of the loop: %.2f s\n", (double)longest_turn / 108e6);
	from = cycles;
	arrives(ayse, GN_MSG, 2, true, 0, "One more.");
	WAIT_FOR("One more.", 20000);
	costs("a message, from the radio to the display", (unsigned)((cycles - from) / MS));
	longest_turn = 0;
	flash.bytes_read = flash.reads = 0;
	off_and_on();
	costs("a start", WAIT_FOR("GRIDNET  01.03.07.12", 60000));
	printf("  %lu bytes are read for it, in %lu pieces\n", flash.bytes_read, flash.reads);
	assert(panel_shows("One more."));
	run(3000);
}

static void report_state(void)
{
	for (unsigned i = 0; i < 5; i++) {
		if (stack[i].size) {
			printf("  %-22s %5u of %5u bytes used\n", stack[i].name, stack[i].base + stack[i].size - stack[i].lowest, stack[i].size);
		}
	}
	printf("  damaged bytes: %lu and %lu; the ESP32-C3 was woken up %lu times and missed %lu bytes\n", chip.uart[0].damaged,
	       chip.uart[1].damaged, radio.woken, radio.missed);
	assert(!chip.uart[0].damaged && !chip.uart[1].damaged);
	printf("  lost bytes: %lu from the ESP32-C3, %lu from the keyboard; the watchdog bit %lu times\n",
	       chip.uart[0].lost, chip.uart[1].lost, chip.resets_by_dog);
	printf("  the longest turn of the loop: %.2f s\n", (double)longest_turn / 108e6);
	printf("  %.0f s, %lu million instructions, flash: %lu pages, %lu sectors erased\n", (double)cycles / 108e6,
	       chip.instructions / 1000000, flash.programs, flash.erases);
}

static unsigned wait_to_say(const char *text, unsigned most, int at)
{
	const uint64_t from = cycles;

	while (!panel_says(text)) {
		if (cycles - from > most * MS) {
			for (unsigned y = 0; y < 15; y++) {
				printf("|%-48s|\n", panel.said[y]);
			}
			fail("line %d: \"%s\" is not on the display", at, text);
		}
		run(10);
	}
	run(100); /* and the rest */
	return (unsigned)((cycles - from) / MS) - 100;
}
#define WAIT_TO_SAY(text, most) wait_to_say(text, most, __LINE__)

static bool installed(const uint8_t *image, uint32_t size)
{
	return !memcmp(chip.rom + BOOT_SIZE, image, size);
}

static void update(unsigned cuts)
{
	static uint8_t first[ROM_SIZE], newer[ROM_SIZE], older[ROM_SIZE], strange[ROM_SIZE], damaged[ROM_SIZE];
	const uint32_t size = read_file(firmware, "gridnet.bin", first, ROM_SIZE);
	uint64_t from;
	unsigned long erased;

	assert(read_file(firmware, "newer.bin", newer, ROM_SIZE) == size && read_file(firmware, "older.bin", older, ROM_SIZE) == size &&
	       read_file(firmware, "strange.bin", strange, ROM_SIZE) == size);
	memcpy(damaged, newer, size);
	damaged[rnd(size)] ^= (uint8_t)(1 << rnd(8));

	WAIT_FOR("Welcome.", 5000);
	write_text("1.3.7.12");
	press(GN_KEY_ENTER);
	WAIT_FOR("GRIDNET  01.03.07.12", 5000);
	press(GN_KEY_ESCAPE);
	arrives(ayse, GN_MSG, 2, true, 0, "This has to stay.");
	WAIT_FOR("This has to stay.", 5000);
	run(1000);
	off_and_on();
	costs("a start without a card", WAIT_FOR("This has to stay.", 5000));
	card(NULL, 0);
	off_and_on();
	costs("a start with a card without an update", WAIT_FOR("This has to stay.", 5000));

	/* What it must not take, and does not even begin with. */
	card(older, size);
	off_and_on();
	WAIT_FOR("This has to stay.", 5000);
	card(first, size);
	off_and_on();
	WAIT_FOR("This has to stay.", 5000);
	card(damaged, size);
	off_and_on();
	costs("noticing that an update is damaged", WAIT_TO_SAY("damaged or not genuine", 5000));
	shot("damaged");
	WAIT_FOR("This has to stay.", 8000);
	card(strange, size);
	off_and_on();
	WAIT_TO_SAY("damaged or not genuine", 5000);
	WAIT_FOR("This has to stay.", 8000);
	assert(!chip.fmc.erases && installed(first, size));

	card(newer, size);
	off_and_on();
	costs("checking an update", WAIT_TO_SAY("Installing version ", 5000));
	run(2000);
	shot("installing");
	costs("installing it", 2000 + WAIT_FOR("This has to stay.", 20000));
	assert(installed(newer, size));
	erased = chip.fmc.erases;
	off_and_on();
	costs("a start with an update that is there already", WAIT_FOR("This has to stay.", 5000));
	assert(chip.fmc.erases == erased);

	/* The power fails at any time. */
	load_firmware(firmware);
	for (unsigned i = 0; i < cuts; i++) {
		off_and_on();
		run(rnd(i % 2 ? 9000 : 2500));
		if (rnd(2)) { /* while it is erasing or writing */
			const uint64_t end = cycles + 100 * MS;

			while (cycles >= chip.fmc.busy_until && cycles < end && chip.in_boot) {
				run_until(cycles + 100);
			}
			if (cycles < chip.fmc.busy_until) {
				run_until(cycles + rnd((uint32_t)(chip.fmc.busy_until - cycles)));
			}
		}
		if (installed(newer, size)) {
			run(3000);
			assert(!chip.in_boot);
			load_firmware(firmware);
		}
	}
	off_and_on();
	WAIT_FOR("This has to stay.", 20000);
	assert(installed(newer, size));

	/* The card is pulled out in the middle, and put back. */
	load_firmware(firmware);
	off_and_on();
	WAIT_TO_SAY("Installing version ", 5000);
	run(2000);
	sd.there = false;
	WAIT_TO_SAY("There is no complete firmware.", 5000);
	shot("no-firmware");
	run(3000);
	sd_power_up();
	sd.there = true;
	WAIT_FOR("This has to stay.", 20000);
	assert(installed(newer, size));

	/* A chip with nothing but the bootloader. */
	memset(chip.rom + BOOT_SIZE, 0xFF, ROM_SIZE - BOOT_SIZE);
	memset(chip.op, 0, sizeof(chip.op));
	card(older, size);
	sd.fails = 30;
	off_and_on();
	from = cycles;
	WAIT_FOR("This has to stay.", 20000);
	assert(installed(older, size) && cycles > from);
	run(1000);
	printf("  the power failed %u times in between\n", cuts);
}

/* The bootloader protects itself, with the power failing at any moment of it. */
static void protect(unsigned cuts)
{
	const uint8_t *const options = chip.fmc.options;
	unsigned locked = 0;

	for (unsigned i = 0; i < cuts; i++) {
		const uint8_t data[] = {(uint8_t)rnd(256), (uint8_t)rnd(256)};
		unsigned long erases;
		unsigned steps = rnd(3) ? rnd(9) : 0;
		bool lost;

		options_factory();
		for (unsigned n = 0; n < 2; n++) {
			chip.fmc.options[4 + 2 * n] = data[n];
			chip.fmc.options[5 + 2 * n] = (uint8_t)~data[n];
		}
		if (i % 4 == 1) { /* half written: looks protected, but the chip does not take it */
			chip.fmc.options[8] = 0xE0;
			chip.fmc.options[9] = 0x1E;
		}
		if (i) { /* the first one gets through */
			off_and_on();
			assert(chip.fmc.wp == UINT32_MAX && !chip.fmc.locked);
			do {
				while (cycles >= chip.fmc.busy_until) {
					assert(chip.in_boot);
					run_until(cycles + 10);
				}
				if (steps) {
					run_until(chip.fmc.busy_until);
				}
			} while (steps--);
			run_until(cycles + rnd((uint32_t)(chip.fmc.busy_until - cycles)));
		}
		off_and_on();
		lost = chip.fmc.locked;
		locked += lost;
		run(3000);
		assert(!chip.in_boot);
		if (!i) {
			assert(options[4] == data[0] && options[6] == data[1]);
		}

		erases = chip.fmc.option_erases;
		off_and_on();
		assert(chip.fmc.wp == 0xFFFFFFE0 && chip.fmc.locked == lost && option_byte(1) == 0xFF);
		run(1000);
		assert(!chip.in_boot && chip.fmc.option_erases == erases);
	}
	printf("  the power failed %u times while the bootloader protected itself; %u times the chip was locked against JTAG after it\n",
	       cuts - 1, locked);
	assert(locked && locked < cuts - 1);

	/* A locked chip still takes an update. */
	static uint8_t newer[ROM_SIZE];
	const uint32_t size = read_file(firmware, "newer.bin", newer, ROM_SIZE);

	chip.fmc.options[0] = 0xBB;
	chip.fmc.options[1] = 0x44;
	card(newer, size);
	off_and_on();
	assert(chip.fmc.locked);
	WAIT_FOR("Welcome.", 20000);
	assert(installed(newer, size) && chip.fmc.locked && chip.fmc.wp == 0xFFFFFFE0);
}

int main(int argc, char **argv)
{

	if (argc < 3) {
		fprintf(stderr, "run <directory> use [<directory>] | full <letters> | update <seed> <how many> | protect <seed> <how many> | cuts <seed> <how many>\n");
		return 2;
	}
	firmware = argv[1];
	load_firmware(firmware);
	memset(flash.data, 0xFF, sizeof(flash.data));
	chip.uart[0].out = radio_gets;
	ds3231_forget();
	options_factory();
	power_up();
	if (!strcmp(argv[2], "protect") && argc > 4) {
		state = (uint32_t)atoi(argv[3]) * 7919 + 1;
		protect((unsigned)atoi(argv[4]));
	}
	if (!strcmp(argv[2], "use")) {
		shots = argc > 3 ? argv[3] : NULL;
		use();
	}
	if (!strcmp(argv[2], "cuts") && argc > 4) {
		state = (uint32_t)atoi(argv[3]) * 7919 + 1;
		cuts((unsigned)atoi(argv[4]));
		return 0;
	}
	if (!strcmp(argv[2], "update") && argc > 4) {
		state = (uint32_t)atoi(argv[3]) * 7919 + 1;
		shots = argc > 5 ? argv[5] : NULL;
		update((unsigned)atoi(argv[4]));
	}
	if (!strcmp(argv[2], "full") && argc > 3) {
		full((unsigned)atoi(argv[3]));
	}
	assert(panel_brightness());
	report_state();
	return chip.resets_by_dog != 0;
}
