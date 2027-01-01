/* SPDX-License-Identifier: GPL-3.0-only */
#include "machine.h"

#include <string.h>

#define COME_BACK 20 /* ms: a held key repeats every 50 */
#define COME_BACK_DARK 40 /* for the button */
#define LOOK_AT_DISPLAY 1000
#define ASK_CLOCK 60000
#define LOOK_AT_RADIO 30000
#define PULL 20 /* ms the ESP32-C3 is held in reset; 10 are needed */
#define READ_IT 3000 /* ms for the user to see why */
/* It may take long to start, so each time it gets twice as long: 10 s to 11 minutes. */
#define PULL_AGAIN 10000
#define PULL_LONGEST 6
/* How long the display stays on without a key: on battery, with the cable, for a letter.
 * For the last ten seconds it is dim. */
#define STAY 120000
#define STAY_WITH_CABLE 600000
#define STAY_FOR_LETTER 30000
#define DIM 10000
#define RING_AGAIN 10000
#define WATCHED 15000 /* since the last key: whoever writes sees the answer come */
#define CALL_AGAIN 600000 /* for a conversation that has been waiting already */
/* For all strangers together, and while nobody touches a key each time twice as long: anybody could
 * empty the battery otherwise. But one of them may need help. */
#define STRANGER_AGAIN 600000
#define STRANGER_LONGEST (16 * STRANGER_AGAIN)

static void on_key(struct gn_machine *m, uint32_t key);

/* ---------------------------------- time ---------------------------------- */

static void ask_clock(struct gn_machine *m)
{
	if (m->now >= m->clock_at) {
		uint32_t time;

		if (gn_clock_get(&m->host->clock, &time)) {
			m->time = time;
		} else if (m->time) {
			m->time += ASK_CLOCK / 1000; /* our own is good enough until it answers */
		}
		m->clock_at = m->now + ASK_CLOCK;
	}
}

static uint32_t on_time(void *ctx)
{
	const struct gn_machine *m = ctx;

	return m->time ? m->time + (uint32_t)((m->now - (m->clock_at - ASK_CLOCK)) / 1000) : 0;
}

static bool on_set_time(void *ctx, uint32_t time)
{
	struct gn_machine *m = ctx;

	if (!gn_clock_set(&m->host->clock, time)) {
		return false;
	}
	m->time = time;
	m->clock_at = m->now + ASK_CLOCK;
	return true;
}

/* --------------------------------- display -------------------------------- */

static void on_draw(void *ctx, unsigned x, unsigned y, enum gn_look look, const uint8_t *cells, size_t len)
{
	struct gn_machine *m = ctx;

	gn_display_draw(&m->display, x, y, look, cells, len);
}

static void on_cursor(void *ctx, unsigned x, unsigned y)
{
	struct gn_machine *m = ctx;

	gn_display_cursor(&m->display, x, y);
}

static void on_light(void *ctx, bool day, unsigned level)
{
	struct gn_machine *m = ctx;

	m->day = day;
	m->level = (uint8_t)level;
	m->dim = false;
	gn_display_light(&m->display, day, level);
}

static void on_ring(void *ctx, unsigned loudness)
{
	const struct gn_machine *m = ctx;

	m->host->ring(m->host->ctx, loudness);
}

/* Instead of the screens, which need the files. */
static void draw_trouble(struct gn_machine *m)
{
	static const char *const lines[] = {
		"The memory chip cannot be read.",
		"Enter  try again",
		"erase  type this word to delete all messages, people and applications",
	};

	on_light(m, false, 3);
	for (unsigned i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
		gn_display_draw(&m->display, 1, 2 + 2 * i, GN_LOOK_NORMAL, (const uint8_t *)lines[i], strlen(lines[i]));
	}
}

static void draw_all(struct gn_machine *m)
{
	if (m->works) {
		gn_ui_redraw(&m->ui);
	} else {
		draw_trouble(m);
	}
}

static void go_dark(struct gn_machine *m)
{
	m->dark = true;
	m->touched_at = m->now - STAY_WITH_CABLE; /* if it was the button: nobody is there from now on */
	m->host->key_light(m->host->ctx, false);
	gn_display_sleep(&m->display);
	if (m->works) {
		gn_ui_away(&m->ui);
	}
}

static void make_light(struct gn_machine *m)
{
	if (m->dark) {
		m->dark = false;
		m->host->key_light(m->host->ctx, m->key_light);
		m->display_at = m->now + LOOK_AT_DISPLAY; /* if it does not wake up */
		if (gn_display_init(&m->display, &m->host->display)) {
			draw_all(m);
		}
	} else if (m->dim) {
		on_light(m, m->day, m->level);
	}
}

/* Somebody is there. */
static void touched(struct gn_machine *m)
{
	m->touched_at = m->now;
	m->stranger_wait = STRANGER_AGAIN;
	if (m->stranger_at > m->now + STRANGER_AGAIN) {
		m->stranger_at = m->now + STRANGER_AGAIN;
	}
	make_light(m);
	if (m->works) {
		gn_ui_back(&m->ui);
	}
}

static void look_for_somebody(struct gn_machine *m)
{
	const int64_t end = m->touched_at + (m->power.cable ? STAY_WITH_CABLE : STAY);
	const int64_t left = (end > m->until ? end : m->until) - m->now;

	if (m->dark) {
		return;
	}
	if (left <= 0) {
		go_dark(m);
	} else if (left <= DIM && !m->dim) {
		gn_display_light(&m->display, m->day, 1);
		m->dim = true;
	}
}

static void look_at_letter(struct gn_machine *m, uint8_t box)
{
	const struct gn_box *b = &m->archive.box[box];
	const bool is_new = b->unread && b->last == m->archive.number && b->last != m->letters;

	m->letters = m->archive.number;
	if (!is_new || (box >= GN_BOX_APPS && box < GN_BOX_PEOPLE)) {
		return;
	}
	if (b->stranger ? m->now >= m->stranger_at : b->unread == 1 || m->now >= m->call_at) {
		m->until = m->now + STAY_FOR_LETTER;
		if (b->stranger) {
			m->stranger_at = m->now + m->stranger_wait;
			m->stranger_wait = m->stranger_wait < STRANGER_LONGEST ? 2 * m->stranger_wait : STRANGER_LONGEST;
		} else {
			m->call_at = m->now + CALL_AGAIN;
		}
		if (m->now >= m->ring_at) {
			m->ring_at = m->now + RING_AGAIN;
			gn_ui_ring(&m->ui, box, !m->dark && m->now - m->touched_at < WATCHED);
		}
		make_light(m);
	}
}

static void look_at_display(struct gn_machine *m)
{
	if (m->dark || m->now < m->display_at) {
		return;
	}
	m->display_at = m->now + LOOK_AT_DISPLAY;
	if (!gn_display_ok(&m->display) && gn_display_init(&m->display, &m->host->display)) {
		draw_all(m);
	}
}

/* -------------------------------- ESP32-C3 -------------------------------- */

static void on_write(void *ctx, const uint8_t *data, size_t len)
{
	struct gn_machine *m = ctx;

	m->host->to_radio(m->host->ctx, data, len);
}

static void on_reply(void *ctx, const struct gn_reply *r)
{
	struct gn_machine *m = ctx;

	if (!gn_post_reply(&m->post, r, m->now)) {
		gn_ui_reply(&m->ui, r);
	}
}

static void on_news(void *ctx, uint8_t news)
{
	struct gn_machine *m = ctx;

	gn_post_news(&m->post, news);
	gn_ui_news(&m->ui, news);
}

static void on_live(void *ctx, struct gn_addr src, uint8_t type, enum gn_trust trust, const uint8_t *text, size_t len)
{
	struct gn_machine *m = ctx;

	gn_post_live(&m->post, src, type, trust, text, len);
}

static void on_other_key(void *ctx, uint32_t key, bool repeated)
{
	struct gn_machine *m = ctx;

	if (!repeated || !m->ignore) {
		on_key(m, key);
	}
}

static void on_silent(void *ctx, bool silent)
{
	struct gn_machine *m = ctx;

	gn_ui_silent(&m->ui, silent);
	m->pulls = 0;
	m->pull_at = silent && !m->pulling ? m->now : m->pull_at;
}

/* It cannot be asked anything, which is the same to the user. Restarting it would not help. */
static void on_mismatch(void *ctx, uint8_t version)
{
	struct gn_machine *m = ctx;

	(void)version;
	m->mismatch = true;
	gn_ui_silent(&m->ui, true);
}

/* If it hangs while nobody asks it anything, messages would be missed without a sign. */
static void look_at_radio(struct gn_machine *m)
{
	if (m->now >= m->radio_at) {
		m->radio_at = m->now + LOOK_AT_RADIO;
		gn_post_news(&m->post, GN_NEWS_STATUS);
	}
}

static void restart_radio(struct gn_machine *m)
{
	if (m->now < m->pull_at || (!m->pulling && !m->screen.silent)) {
		return;
	}
	m->pulling = !m->pulling;
	m->host->reset_radio(m->host->ctx, m->pulling);
	if (m->pulling) {
		m->pull_at = m->now + PULL;
	} else {
		m->pull_at = m->now + ((int64_t)PULL_AGAIN << m->pulls);
		m->pulls = (uint8_t)(m->pulls + (m->pulls < PULL_LONGEST));
	}
}

/* ---------------------------------- files --------------------------------- */

static bool on_installed(void *ctx, const struct gn_app_name *app)
{
	const struct gn_machine *m = ctx;

	return gn_apps_installed(&m->apps, app);
}

static bool on_named(void *ctx, struct gn_addr who)
{
	const struct gn_machine *m = ctx;
	uint8_t name[GN_NAME_MAX];

	return gn_contacts_name(&m->contacts, who, name) > 0;
}

static void on_changed(void *ctx, uint8_t box)
{
	struct gn_machine *m = ctx;

	gn_ui_changed(&m->ui);
	if (box != GN_NO_BOX) {
		look_at_letter(m, box);
	}
}

static void on_trouble(void *ctx, bool trouble)
{
	struct gn_machine *m = ctx;

	gn_ui_trouble(&m->ui, trouble);
}

static void begin(struct gn_machine *m, bool erase)
{
	const struct gn_screen_callbacks screen = {m, on_write, on_reply, on_news, on_live, on_other_key, on_silent, on_mismatch};
	const struct gn_post_callbacks post = {m, on_time, on_installed, on_named, on_changed, on_trouble};
	const struct gn_ui_host ui = {m, on_draw, on_cursor, on_time, on_set_time, on_light, on_ring};

	/* As long as the first line of draw_trouble(), and in its place. */
	static const char wait[] = "GRIDNET is starting            ";

	m->typed = 0;
	on_light(m, false, 3);
	gn_display_draw(&m->display, 1, 2, GN_LOOK_NORMAL, (const uint8_t *)wait, sizeof(wait) - 1);
	m->works = m->host->mount(m->host->ctx, erase) && gn_archive_load(&m->archive, m->host->files) &&
		   gn_contacts_load(&m->contacts, m->host->files);
	if (!m->works) {
		draw_trouble(m);
		return;
	}
	m->letters = m->archive.number;
	m->stranger_wait = STRANGER_AGAIN;
	gn_screen_init(&m->screen, &screen, m->now);
	gn_post_init(&m->post, &m->archive, &m->screen, &post);
	gn_apps_init(&m->apps, &m->host->apps, &m->archive, &m->post);
	gn_ui_init(&m->ui, &ui, &m->archive, &m->post, &m->contacts, &m->apps);
	gn_ui_power(&m->ui, m->power.percent, m->power.cable);
}

/* ---------------------------------- power --------------------------------- */

static void leave(struct gn_machine *m, enum gn_power_end why)
{
	static const char *const reasons[] = {
		[GN_POWER_BUTTON] = "GRIDNET switches off when you let go of the button.",
		[GN_POWER_EMPTY] = "The battery is empty. GRIDNET switches off.",
	};
	uint8_t row[GN_UI_WIDTH];

	make_light(m);
	memset(row, ' ', sizeof(row));
	gn_display_cursor(&m->display, GN_UI_WIDTH, 0);
	for (unsigned y = 0; y < GN_UI_HEIGHT; y++) {
		gn_display_draw(&m->display, 0, y, GN_LOOK_NORMAL, row, sizeof(row));
	}
	gn_display_draw(&m->display, 2, 12, GN_LOOK_BRIGHT, (const uint8_t *)reasons[why], strlen(reasons[why]));
	m->leaving = true;
	m->off_at = m->now + (why == GN_POWER_BUTTON ? 0 : READ_IT);
}

/* True if nothing else is to be done any more. No file is being written now. */
static bool look_at_power(struct gn_machine *m)
{
	const struct gn_power_host *host = &m->host->power;
	enum gn_power_end end;
	bool changed = false;

	if (!m->leaving) {
		end = gn_power_run(&m->power, host, m->now, &changed);
		if (end > GN_POWER_TOUCHED) {
			leave(m, end);
		} else if (end == GN_POWER_TOUCHED && m->dark) {
			touched(m);
		} else if (end == GN_POWER_TOUCHED) {
			go_dark(m);
		}
		if (end <= GN_POWER_TOUCHED && changed && m->works) {
			gn_ui_power(&m->ui, m->power.percent, m->power.cable);
		}
	}
	if (m->leaving && m->now >= m->off_at) {
		host->off(host->ctx);
	}
	return m->leaving;
}

/* -------------------------------- everything ------------------------------ */

static void on_key(struct gn_machine *m, uint32_t key)
{
	static const char word[] = "erase";

	if (key) {
		const bool was_dark = m->dark;

		touched(m);
		m->ignore = was_dark;
		if (was_dark) {
			return; /* whoever pressed it could not see what it does */
		}
	}
	if (key == GN_KEY_KEYBOARD) {
		m->key_light = !m->key_light;
		m->host->key_light(m->host->ctx, m->key_light);
	} else if (key && m->works) {
		gn_ui_key(&m->ui, key);
	} else if (key == GN_KEY_ENTER) {
		begin(m, false);
	} else if (key) {
		m->typed = key == (uint8_t)word[m->typed] ? (uint8_t)(m->typed + 1) : key == (uint8_t)word[0];
		if (!word[m->typed]) {
			begin(m, true);
		}
	}
}

void gn_machine_init(struct gn_machine *m, const struct gn_machine_host *host, int64_t now)
{
	memset(m, 0, sizeof(*m));
	m->host = host;
	m->now = now;
	m->clock_at = now;
	m->display_at = now + LOOK_AT_DISPLAY;
	m->touched_at = now;
	m->call_at = now;
	m->key_light = true;
	host->key_light(host->ctx, true);
	host->reset_radio(host->ctx, false);
	gn_keyboard_init(&m->keyboard);
	ask_clock(m);
	gn_power_init(&m->power, &host->power, now);
	gn_display_init(&m->display, &host->display);
	begin(m, false);
}

void gn_machine_radio(struct gn_machine *m, uint8_t byte, int64_t now)
{
	m->now = now;
	if (m->works && !m->leaving) {
		gn_screen_push(&m->screen, byte, now);
	}
}

void gn_machine_keyboard(struct gn_machine *m, uint8_t byte, int64_t now)
{
	m->now = now;
	if (!m->leaving) {
		on_key(m, gn_keyboard_push(&m->keyboard, byte, now));
	}
}

static int64_t earlier(int64_t a, int64_t b)
{
	return a < b ? a : b;
}

int64_t gn_machine_run(struct gn_machine *m, int64_t now)
{
	int64_t next = now + (m->dark ? COME_BACK_DARK : COME_BACK);
	uint32_t key;

	m->now = now;
	if (look_at_power(m)) {
		return next;
	}
	key = gn_keyboard_run(&m->keyboard, now);
	if (!m->ignore) {
		on_key(m, key);
	}
	look_for_somebody(m);
	ask_clock(m);
	look_at_display(m);
	if (!m->works) {
		return next;
	}
	gn_screen_run(&m->screen, now);
	if (m->mismatch && m->screen.greeted) {
		m->mismatch = false; /* it has been updated */
		gn_ui_silent(&m->ui, false);
	}
	look_at_radio(m);
	restart_radio(m);
	gn_ui_run(&m->ui, now); /* before the letters, so that a person does not wait for a hundred */
	gn_post_run(&m->post, now);
	if (m->apps.job != GN_APPS_IDLE || (m->apps.state == GN_APPS_RUNNING && m->apps.status == GN_FORTH_BUSY)) {
		return now;
	}
	return earlier(next, earlier(gn_screen_next(&m->screen), gn_post_next(&m->post)));
}
