/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Applications in Forth (docs/firmware-arch.md, "Forth VM"): which there are, copying
 * them from the microSD card, deleting them, and running one.
 *
 *     /lfs/apps/SHOP.FTH       its source text
 *     /lfs/apps/SHOP.ALL       if there: it may call everybody
 *     /lfs/apps/SHOP/          what it stores, see forth/files.h
 *     /lfs/apps/SHOP.NEW       half a copy, after a power cut
 *     /SD:/apps/shop.fth       on the card
 *
 * One runs at a time, and goes on while the user looks at something else. So what it
 * draws goes to the end of its RAM chip, and from there to the display when it is in
 * front.
 */
#ifndef GRIDNET_APPS_H
#define GRIDNET_APPS_H

#include "../archive/post.h"
#include "../forth/files.h"
#include "../forth/forth.h"

#define GN_APPS_LISTED 32
#define GN_APPS_SOURCE_MAX (64 * 1024)
#define GN_APPS_KEYS 8

struct gn_apps_host {
	void *ctx;
	/* The RAM chip, GN_FORTH_MEMORY_MAX bytes, as in struct gn_forth_host. */
	bool (*read)(void *ctx, uint32_t addr, uint8_t *data);
	bool (*write)(void *ctx, uint32_t addr, const uint8_t *data);
	/* The card is needed from now on, or is not. False if there is none. */
	bool (*card)(void *ctx, bool on);
};

enum gn_apps_state { GN_APPS_NONE, GN_APPS_RUNNING, GN_APPS_FINISHED, GN_APPS_FAILED };
enum gn_apps_job { GN_APPS_IDLE, GN_APPS_COPYING, GN_APPS_DELETING };

struct gn_apps {
	/* What runs, or has. */
	struct gn_app_name name;
	enum gn_apps_state state;
	enum gn_forth_status status;
	bool unreadable; /* why it failed; otherwise forth.error */
	struct gn_forth forth;

	/* The list, sorted, of the Terminal or the card. */
	bool card;
	uint8_t count;
	uint32_t may_call; /* a bit for each */
	struct gn_app_name list[GN_APPS_LISTED];

	enum gn_apps_job job;
	bool job_failed; /* the last one */
	struct gn_app_name job_name;
	uint32_t job_at, job_size;

	/* Private to apps.c. */
	struct gn_apps_host host;
	struct gn_archive *archive;
	struct gn_post *post;
	struct gn_files files;
	uint32_t source_at, source_size;
	uint8_t source[64];
	uint32_t keys[GN_APPS_KEYS];
	uint8_t key_count;
	uint8_t top, x, y; /* the first row in the chip; where it prints */
	uint32_t dirty;    /* rows the display does not have */
	bool changed;      /* what the list shows */
};

/* `archive` has been loaded. */
void gn_apps_init(struct gn_apps *a, const struct gn_apps_host *host, struct gn_archive *archive, struct gn_post *post);
/* For struct gn_post_callbacks. */
bool gn_apps_installed(const struct gn_apps *a, const struct gn_app_name *name);

/* Some steps of the application and of the job. True if a state or the list is another. */
bool gn_apps_run(struct gn_apps *a, int64_t now);

/* False if there is no card, or if the directory cannot be read. */
bool gn_apps_list(struct gn_apps *a, bool card);
bool gn_apps_start(struct gn_apps *a, const struct gn_app_name *name);
void gn_apps_stop(struct gn_apps *a);
void gn_apps_key(struct gn_apps *a, uint32_t key);
/* 80 cells of its screen, as in text.h. */
void gn_apps_row(struct gn_apps *a, unsigned y, uint8_t *cells);

/* From the card. One of that name is replaced, what it has stored remains. */
void gn_apps_copy(struct gn_apps *a, const struct gn_app_name *name);
/* With what it has stored and the messages for it. */
void gn_apps_delete(struct gn_apps *a, const struct gn_app_name *name);
void gn_apps_cancel(struct gn_apps *a); /* copying */
bool gn_apps_allow(struct gn_apps *a, unsigned index, bool may_call);

#endif
