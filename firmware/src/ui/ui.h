/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The Terminal's screens (docs/screens.md): conversations, writing, the address book,
 * pairing, applications, the Terminal itself. 80 by 25 characters. Plain C99, no RTOS, no allocation.
 *
 * It keeps no copy of the screen, as the display has one. gn_ui_redraw() makes
 * everything anew, light first. Applications run in gn_ui_run().
 *
 *     reply:    if (!gn_post_reply(&post, r, now)) { gn_ui_reply(&ui, r); }
 *     news:     gn_post_news(&post, news); gn_ui_news(&ui, news);
 *     silent:   gn_ui_silent(&ui, silent);
 *     changed:  gn_ui_changed(&ui);
 *     trouble:  gn_ui_trouble(&ui, trouble);
 *     battery:  gn_ui_power(&ui, percent, cable);
 *     ring:     gn_ui_ring(&ui, box, watched); for a letter in that box; `watched` if somebody is there
 *     away:     gn_ui_away(&ui);              the display is dark: until the next key, what
 *                                             comes counts as not read
 *     and in the loop, after gn_screen_run():
 *               gn_ui_key(&ui, key);        for each
 *               gn_ui_run(&ui, now);        before gn_post_run(), so that a person
 *               gn_post_run(&post, now);    does not wait for a hundred messages
 */
#ifndef GRIDNET_UI_H
#define GRIDNET_UI_H

#include "../archive/post.h"
#include "apps.h"
#include "contacts.h"

#define GN_UI_WIDTH 80
#define GN_UI_HEIGHT 25

enum gn_look {
	GN_LOOK_NORMAL,
	GN_LOOK_DIM,
	GN_LOOK_BRIGHT,
	GN_LOOK_INVERSE,
};

/* The colours, one byte each: RRRGGGBB. GN_LOOK_INVERSE is `back` on ink[0]. */
struct gn_palette {
	uint8_t back, ink[3];
};
extern const struct gn_palette gn_ui_palette[2]; /* by night, by day */

#define GN_LIGHT_LEVELS 5
#define GN_LOUDEST 3
#define GN_LOW_BATTERY 10 /* percent */

/* Keys are characters, or one of these. */
enum gn_key {
	GN_KEY_BACKSPACE = 0x08,
	GN_KEY_TAB = 0x09,
	GN_KEY_ENTER = 0x0D,
	GN_KEY_ESCAPE = 0x1B,
	GN_KEY_UP = 0xF700,
	GN_KEY_DOWN,
	GN_KEY_LEFT,
	GN_KEY_RIGHT,
	/* As L, - and +, but also while one types. */
	GN_KEY_LIGHT,
	GN_KEY_DARKER,
	GN_KEY_BRIGHTER,
	GN_KEY_KEYBOARD, /* the light of the keys; not for gn_ui_key() */
};

struct gn_ui_host {
	void *ctx;
	/* Cells as in text.h, all within the screen. */
	void (*draw)(void *ctx, unsigned x, unsigned y, enum gn_look look, const uint8_t *cells, size_t len);
	/* Where one types; x is GN_UI_WIDTH if nowhere. */
	void (*cursor)(void *ctx, unsigned x, unsigned y);
	/* Seconds since 1970 in local time, 0 if the clock has not been set. */
	uint32_t (*time)(void *ctx);
	bool (*set_time)(void *ctx, uint32_t time);
	/* The palette from now on, and the backlight from 1 to GN_LIGHT_LEVELS. Called
	 * before anything is drawn; if `day` changes, everything is drawn anew. */
	void (*light)(void *ctx, bool day, unsigned level);
	void (*ring)(void *ctx, unsigned loudness); /* from 1 to GN_LOUDEST */
};

/* All private to ui.c. */
struct gn_ui {
	struct gn_ui_host host;
	struct gn_archive *archive;
	struct gn_post *post;
	struct gn_screen *screen;
	struct gn_contacts *contacts;
	struct gn_apps *apps;

	uint8_t view, before; /* and where Escape goes from the view of a person */
	uint8_t draw;         /* what has to be drawn */
	uint32_t minute;      /* that the clock shows */
	bool silent, trouble, conflicts, cable, away;
	uint8_t battery; /* percent; more than 100 if it is not known */
	const char *notice;
	uint8_t light[4]; /* whether it is day, the levels by night and by day, and the loudness or 0 */

	uint8_t box;     /* chosen in the list of conversations */
	uint8_t person;  /* chosen in the address book */
	uint8_t app;     /* chosen in the list of applications */
	uint8_t back;    /* so many letters further up in a conversation */
	bool strangers;  /* the conversation is their broadcasts */
	struct gn_addr who;

	/* What is being typed. */
	uint8_t typing; /* what for */
	uint8_t len, at;
	uint8_t text[GN_LETTER_MAX];
	struct gn_addr draft; /* for whom, if it is a letter */

	/* To be asked, and what came of it. */
	uint16_t want;
	uint8_t asked;
	bool has_peer, peer_known, peer_conflict;
	uint8_t cost, iface;
	uint8_t print[GN_FINGERPRINT_SIZE], offered[GN_FINGERPRINT_SIZE];
	struct gn_addr rival; /* the address of the conflict */
	uint8_t rival_index;
	uint8_t key[GN_KEY_SIZE];
	struct gn_addr own;
	uint8_t step, found_count, chosen;
	bool take_over;
	uint32_t code; /* to be typed on the Bluetooth keyboard */
	struct {
		uint8_t id[8];
		bool owned;
		int8_t strength;
	} found[GN_SCREEN_FOUND];

	uint8_t row[GN_UI_WIDTH];
};

void gn_ui_init(struct gn_ui *u, const struct gn_ui_host *host, struct gn_archive *archive, struct gn_post *post,
		struct gn_contacts *contacts, struct gn_apps *apps);
void gn_ui_key(struct gn_ui *u, uint32_t key);
void gn_ui_run(struct gn_ui *u, int64_t now);
void gn_ui_redraw(struct gn_ui *u);

void gn_ui_reply(struct gn_ui *u, const struct gn_reply *r);
void gn_ui_news(struct gn_ui *u, uint8_t news);
void gn_ui_changed(struct gn_ui *u);
void gn_ui_silent(struct gn_ui *u, bool silent);
void gn_ui_trouble(struct gn_ui *u, bool trouble);
void gn_ui_power(struct gn_ui *u, uint8_t percent, bool cable);
/* Unless the sound is off, or somebody has that conversation before them. */
void gn_ui_ring(struct gn_ui *u, uint8_t box, bool watched);
void gn_ui_away(struct gn_ui *u);
void gn_ui_back(struct gn_ui *u); /* gn_ui_key() does it, too */

#endif
