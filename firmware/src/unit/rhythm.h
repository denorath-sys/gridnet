/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The common clock of the mesh (docs/channels.md C6). A Terminal on a battery cannot listen all the
 * time, and on the mesh nobody keeps a frame for it. So all of them listen at the same moment, for a
 * tenth of a second every two seconds, and whoever has something to send waits for it.
 *
 * There is no master. A small frame says what the clock of its sender shows, and whoever hears a
 * clock that is ahead sets its own to it. So all agree on the one that has run longest.
 *
 * For a message, or if more is waiting than fits, the same frame asks those around to go on
 * listening until the next window. Plain C99.
 *
 * None of it is signed. Somebody who lies about the clock can do no more than somebody who jams the
 * radio, and there is a limit to how long others can keep us awake.
 */
#ifndef GRIDNET_RHYTHM_H
#define GRIDNET_RHYTHM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ms */
#define GN_CYCLE 2000
#define GN_OPEN 100 /* of each cycle, for sending */

#define GN_CLOCK_SIZE 13
#define GN_CLOCK_MAGIC "GNT1" /* no packet and no pairing frame begins like this */
#define GN_FORMER 3

struct gn_rhythm {
	/* From 0 to `max`, both included. */
	uint32_t (*random)(void *ctx, uint32_t max);
	void *ctx;
	int64_t now;	/* of the last call */
	int64_t offset; /* what the common clock shows is `now` and this */
	bool on;	/* we use the mesh */
	bool awake;	/* is our radio to listen? */
	int64_t settled;     /* from then on we may send: we have heard those who are there */
	int64_t awake_until; /* also outside of the window */
	int64_t open_until;  /* those around us stay awake because we have asked them: we may send */
	int64_t gap_until;   /* after a frame of ours */
	int64_t allowance;   /* for how many ms others may still keep us awake; it grows with time */
	int64_t search_at;   /* next time that we listen for a whole cycle, for others with another clock */
	int64_t heard;	     /* somebody who agrees */

	/* The window that is open, or else the next. What is counted from its start is in ms. */
	int64_t window;
	uint32_t guard; /* we listen this much earlier and later */
	uint32_t clock_in, send_in;
	uint8_t call; /* so many hops are to stay awake: what we say in this window */
	uint8_t calls; /* how often still */
	bool clock_out; /* we or somebody we hear has said the time in it */

	int64_t tell_at, told_at; /* the time, at once, because somebody has it wrong; or INT64_MAX */
	bool must_tell;
	/* When we have set our clock, those we had it from still listen at the old moment. */
	struct {
		int64_t at;
		uint8_t left;
	} former[GN_FORMER];
	uint8_t next_former;
};

void gn_rhythm_init(struct gn_rhythm *r, uint32_t (*random)(void *ctx, uint32_t max), void *ctx, int64_t now);
/* We begin or stop to use the mesh. */
void gn_rhythm_switch(struct gn_rhythm *r, bool on, int64_t now);
/* False if the frame is not about the clock. */
bool gn_rhythm_hear(struct gn_rhythm *r, const uint8_t *frame, size_t len, int64_t now);
/* Any other frame. If it comes outside of the window, its sender has another clock. */
void gn_rhythm_stray(struct gn_rhythm *r, int64_t now);
/* Something is to be sent, and is it worth keeping those around us awake? */
enum gn_demand { GN_NO_DEMAND, GN_ROUTINE, GN_URGENT };
/* Does what is due. True if `frame` is to be sent now. */
bool gn_rhythm_run(struct gn_rhythm *r, enum gn_demand waiting, uint8_t frame[GN_CLOCK_SIZE], int64_t now);
/* May we send now? If so, and if we do, call gn_rhythm_sent(). */
bool gn_rhythm_may_send(const struct gn_rhythm *r, int64_t now);
void gn_rhythm_sent(struct gn_rhythm *r, int64_t now);
/* When to call gn_rhythm_run() again. */
int64_t gn_rhythm_next(const struct gn_rhythm *r, enum gn_demand waiting);

#endif
