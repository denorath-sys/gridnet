/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The user's messages, on the flash chip of the main processor
 * (docs/firmware-arch.md, "Message archive"). Plain C99, no RTOS, no allocation.
 *
 * There is a box for each person, with what they wrote and what was written to them,
 * two for broadcasts and two for each application. A box keeps the last 128. So
 * whoever sends without end only pushes out their own messages.
 *
 *     /lfs/mail/index      96 entries of 20 bytes, one for each box
 *     /lfs/mail/2/A5       box 2A, places 80 to 95: 256 bytes each, 4 KB together
 *
 * What is in a place is true. The index only says where the end is, and is at most
 * one letter behind, as a letter is written first. gn_archive_load() catches up.
 *
 * Storing a letter takes some 150 ms, and LittleFS needs some stack. All of this, the
 * callbacks of src/console/screen.h and post.h belong in one and the same task.
 */
#ifndef GRIDNET_ARCHIVE_H
#define GRIDNET_ARCHIVE_H

#include "../files/fs.h"
#include "../forth/app.h"
#include "../protocol/packet.h"

#define GN_BOXES 96
#define GN_BOX_CALLS 0          /* broadcasts: our own, and from acquaintances */
#define GN_BOX_STRANGE_CALLS 1
#define GN_BOX_APPS 2           /* the first of 14: 7 applications, each with one for strangers */
#define GN_BOX_PEOPLE 16        /* the first of 80 */
#define GN_MAX_STRANGERS 24     /* that can have one of those */
#define GN_PLACES 128           /* in each box */
#define GN_PLACES_IN_PART 16
#define GN_PLACE_SIZE 256
#define GN_LETTER_MAX 214
#define GN_MAX_UNSENT 32
#define GN_NO_BOX 0xFF

enum gn_letter_state {
	GN_LETTER_NONE,
	GN_LETTER_RECEIVED,
	GN_LETTER_UNSENT,    /* the ESP32-C3 does not have it yet */
	GN_LETTER_SENT,      /* it has, and goes on trying */
	GN_LETTER_DELIVERED, /* or, if it is a broadcast, sent */
	GN_LETTER_GIVEN_UP,
	GN_LETTER_REFUSED,   /* cannot be sent at all */
};

struct gn_letter {
	uint32_t number;   /* counts all letters, never twice */
	struct gn_addr who; /* from or to */
	uint32_t time;     /* as the host gave it, 0 if it did not know */
	uint32_t id;       /* at the ESP32-C3, 0 if it had none */
	uint32_t seq;
	uint8_t type;      /* enum gn_type */
	uint8_t trust;     /* enum gn_trust */
	uint8_t state;     /* enum gn_letter_state */
	bool is_signed;
	uint8_t len;
	/* Where it is, not stored. */
	uint8_t box, place;
};

struct gn_box {
	uint8_t key[8]; /* address, or name of the application; zeros: free */
	uint32_t last;  /* number of the newest letter */
	uint8_t next, count;
	uint8_t unread; /* for an application: not taken yet */
	uint8_t pending : 7; /* of our letters, without an outcome */
	uint8_t stranger : 1;
};

struct gn_archive {
	struct gn_fs fs;
	struct gn_box box[GN_BOXES];
	uint32_t number;  /* the last one given to a letter */
	uint32_t seq;     /* the highest that any letter of ours got; not lost with the letter */
	uint8_t unsent;
	uint8_t place[GN_PLACE_SIZE];
};

/* False if the flash chip or its file system does not work. */
bool gn_archive_load(struct gn_archive *a, const struct gn_fs *fs);

/* `known`: the ESP32-C3 says so. Whoever the user has written to is, too.
 * `letter` as it came: who, time, id, seq, type, trust, len. True if it may now be
 * removed at the ESP32-C3: it is stored, or was before, or nobody wants it: an
 * APP_DATA for an application that is not `installed`, or that has 128 waiting.
 * `letter->box` is where it went, or GN_NO_BOX. */
bool gn_archive_receive(struct gn_archive *a, struct gn_letter *letter, bool known, const uint8_t *text,
			bool (*installed)(void *ctx, const struct gn_app_name *app), void *ctx);

/* Something to be sent. To FF.FF.FF.FF it becomes a broadcast. False if it cannot be
 * stored, or if 32 have not even left yet. */
bool gn_archive_compose(struct gn_archive *a, struct gn_addr to, bool is_signed, uint32_t time, const uint8_t *text,
			size_t len);
/* The oldest that is GN_LETTER_UNSENT. False if there is none, and then `unsent` is 0,
 * or if it cannot be read. */
bool gn_archive_unsent(struct gn_archive *a, struct gn_letter *letter, uint8_t text[GN_LETTER_MAX]);
/* What became of it. False if that cannot be stored now. If the letter is no longer
 * there, it does nothing and returns true. */
bool gn_archive_update(struct gn_archive *a, const struct gn_letter *letter, enum gn_letter_state state, uint32_t seq);
bool gn_archive_settle(struct gn_archive *a, uint32_t seq, bool delivered);

/* For the screen. The box with the newest letter older than number `before`, or
 * GN_NO_BOX: from UINT32_MAX on that gives all, newest first, without those of
 * applications. An empty one is not there. */
uint8_t gn_archive_box(const struct gn_archive *a, uint32_t before);
uint8_t gn_archive_find(const struct gn_archive *a, struct gn_addr who);
/* Letter 0 of a box is the newest. False if there is none, or it cannot be read. */
bool gn_archive_letter(struct gn_archive *a, uint8_t box, unsigned back, struct gn_letter *letter,
		       uint8_t text[GN_LETTER_MAX]);
bool gn_archive_mark_read(struct gn_archive *a, uint8_t box);
/* A box with all that is in it. What has not left yet never will. */
bool gn_archive_delete(struct gn_archive *a, uint8_t box);

/* For applications. Is there a letter for this one? */
bool gn_archive_has(const struct gn_archive *a, const struct gn_app_name *app);
/* The oldest; from then on it is taken. */
bool gn_archive_take(struct gn_archive *a, const struct gn_app_name *app, struct gn_letter *letter,
		     uint8_t text[GN_LETTER_MAX]);

#endif
