/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Carries letters between the ESP32-C3 (src/console/screen.h) and the archive, by the
 * rules of docs/console.md, so that a power cut on either side neither loses one nor
 * sends or shows one twice. One question to the ESP32-C3 at a time is allowed; the
 * user interface asks its own whenever none is open, and this goes on
 * afterwards, with the next gn_post_run().
 *
 *     in the callbacks of struct gn_screen:
 *             reply:  if (!gn_post_reply(&post, r, now)) { it was the user interface's }
 *             news:   gn_post_news(&post, news)
 *             live:   gn_post_live(&post, ...)
 *     and in the loop, after gn_screen_run():
 *             gn_post_run(&post, now);
 */
#ifndef GRIDNET_POST_H
#define GRIDNET_POST_H

#include "../console/screen.h"
#include "archive.h"

struct gn_post_callbacks {
	void *ctx;
	/* Seconds since whenever, 0 if the clock has not been set. */
	uint32_t (*time)(void *ctx);
	bool (*installed)(void *ctx, const struct gn_app_name *app);
	/* Is it in the address book? Then it is no stranger, even if the radio part has hardly heard of it. */
	bool (*named)(void *ctx, struct gn_addr who);
	/* A letter has come to this box, or one in it has changed. GN_NO_BOX: in any, or
	 * `status` has. */
	void (*changed)(void *ctx, uint8_t box);
	/* The archive cannot be written, or can again. Meanwhile the ESP32-C3 keeps
	 * what arrives. */
	void (*trouble)(void *ctx, bool trouble);
};

struct gn_post {
	struct gn_archive *archive;
	struct gn_screen *screen;
	struct gn_post_callbacks cb;
	struct gn_status status; /* as last heard, for the user interface */
	bool has_status;

	/* Private to post.c. */
	uint8_t news;
	uint8_t asked; /* what was, enum gn_wire_kind, or 0 */
	bool full, trouble;
	int64_t again_at;
	uint32_t mail_id; /* is in the archive, to be removed */
	uint32_t told;    /* is in the archive, to be confirmed */
	uint32_t seq;     /* the highest there is */
	uint8_t result;   /* enum gn_letter_state: what became of `letter`, to be stored */
	uint32_t got;     /* and its number */
	struct gn_letter letter; /* being sent */
	struct {
		bool waiting, asked;
		struct gn_addr to;
		uint8_t len;
		uint8_t text[GN_LETTER_MAX];
	} app; /* what an application sends */
};

/* After gn_archive_load() and gn_screen_init(). */
void gn_post_init(struct gn_post *p, struct gn_archive *archive, struct gn_screen *screen,
		  const struct gn_post_callbacks *cb);
void gn_post_run(struct gn_post *p, int64_t now);
/* If it waits for a retry, when to come back; or else INT64_MAX. */
int64_t gn_post_next(const struct gn_post *p);
bool gn_post_reply(struct gn_post *p, const struct gn_reply *r, int64_t now);
void gn_post_news(struct gn_post *p, uint8_t news);
/* A broadcast that the ESP32-C3 had no room for. Games are not for here. */
void gn_post_live(struct gn_post *p, struct gn_addr src, uint8_t type, enum gn_trust trust, const uint8_t *text,
		  size_t len);

/* For the callbacks of struct gn_forth_host. What an application sends is not in the
 * archive: if the power fails before it has left, it is lost, like the application's
 * own state. False if the one before has not left yet. */
bool gn_post_app_send(struct gn_post *p, const struct gn_app_name *app, struct gn_addr to, const uint8_t *text,
		      size_t len);

#endif
