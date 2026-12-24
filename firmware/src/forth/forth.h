/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The Forth in which users write applications (docs/firmware-arch.md, "Forth
 * VM"). The reference is tools/forth-vm, and firmware/tests holds this to it.
 *
 * The compiled program, its strings and its variables are not in the processor's
 * RAM but in a chip on the SPI bus, 128 KB on the Main Board. They are read
 * through a cache of 512 bytes; with the stacks, struct gn_forth is under 2 KB.
 * Plain C99, no RTOS, no allocation.
 *
 * An application is not trusted. It has no way to name an address outside its own
 * variables: a value knows whether it is a number or a string, and only the VM makes
 * strings. What the memory chip returns is not trusted either, nor what is in a
 * message or a file.
 * An application can loop for ever, so it runs a number of steps at a time:
 *
 *     gn_forth_init(&f, &host, 128 * 1024);
 *     for (;;) {
 *             switch (gn_forth_run(&f, now, 1000)) {
 *             case GN_FORTH_DONE: ...     the source text is at its end
 *             case GN_FORTH_BUSY:         call again, after looking at other things
 *             case GN_FORTH_WAITING:      not before f.wait_until
 *             case GN_FORTH_KEY:          when there is one
 *             case GN_FORTH_MESSAGE:      when there is one
 *             case GN_FORTH_SENDING:      when the last message is on its way
 *             case GN_FORTH_FAILED: ...   f.error, f.line, f.token
 *             }
 *     }
 *
 * After GN_FORTH_DONE and GN_FORTH_FAILED one may go on with more source text, as
 * a prompt does. The words defined so far remain.
 */
#ifndef GRIDNET_FORTH_H
#define GRIDNET_FORTH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../protocol/packet.h"
#include "app.h"

#define GN_FORTH_STACK 64
#define GN_FORTH_CALLS 64
#define GN_FORTH_LOOPS 16
#define GN_FORTH_NESTING 16 /* of IF, BEGIN and DO in one definition */
#define GN_FORTH_NAME_MAX 31
#define GN_FORTH_STRING_MAX 255
#define GN_FORTH_MEMORY_MAX (128 * 1024)
#define GN_FORTH_TEXTS 8 /* one part in so many of the memory is for texts from elsewhere than the source text */
#define GN_FORTH_COLUMNS 80
#define GN_FORTH_ROWS 25
#define GN_FORTH_MESSAGE_MAX 206 /* and the name of the application, see app.h */
#define GN_FORTH_BROADCAST_MAX 134
#define GN_FORTH_RATE 5 /* messages in a second; SEND-MSG waits if there are more */
#define GN_FORTH_WRITES 1000 /* to files, at once; PUT-LINE and ERASE wait if there are more */
#define GN_FORTH_WRITE_EVERY 5000 /* ms, in the long run. The flash chip wears out */

#define GN_FORTH_LINE 32
#define GN_FORTH_LINES 16
#define GN_FORTH_BUCKETS 64

enum gn_forth_status {
	GN_FORTH_DONE,
	GN_FORTH_BUSY,
	GN_FORTH_WAITING,
	GN_FORTH_KEY,
	GN_FORTH_MESSAGE,
	GN_FORTH_SENDING,
	GN_FORTH_FAILED,
};

enum gn_forth_error {
	GN_FORTH_OK,
	GN_FORTH_UNKNOWN_WORD, /* it is in `token` */
	GN_FORTH_UNDERFLOW,
	GN_FORTH_OVERFLOW, /* of the stack */
	GN_FORTH_TOO_DEEP, /* calls, loops or nesting */
	GN_FORTH_WRONG_TYPE, /* a string where a number is needed, or the reverse */
	GN_FORTH_BAD_VALUE,
	GN_FORTH_BAD_ADDRESS, /* of a variable */
	GN_FORTH_DIVISION, /* by zero */
	GN_FORTH_SYNTAX,
	GN_FORTH_TOO_LONG, /* name, number or string */
	GN_FORTH_NO_ROOM,
	GN_FORTH_NO_LOOP, /* I outside of one */
	GN_FORTH_MEMORY, /* the chip does not work */
	GN_FORTH_STORAGE, /* the files are full, or cannot be read or written */
	/* Against the rules of the sandbox: */
	GN_FORTH_MESSAGE_SIZE,
	GN_FORTH_NO_BROADCAST,
};

struct gn_forth_host {
	void *ctx;
	/* GN_FORTH_LINE bytes at a multiple of that. */
	bool (*read)(void *ctx, uint32_t addr, uint8_t *data);
	bool (*write)(void *ctx, uint32_t addr, const uint8_t *data);
	/* The next byte of the source text, UTF-8, or -1 at its end. */
	int (*source)(void *ctx);
	/* What . ." EMIT and CR print, UTF-8. */
	void (*print)(void *ctx, const uint8_t *text, size_t len);
	/* Always inside the screen: `len` bytes, but no more characters than fit. */
	void (*screen)(void *ctx, unsigned x, unsigned y, const uint8_t *text, size_t len);
	void (*clear)(void *ctx);
	/* The next key as a Unicode character, or -1 if there is none. Only `take`
	 * removes it. */
	int32_t (*key)(void *ctx, bool take);
	/* False if it cannot be taken now; then it is offered again. */
	bool (*send)(void *ctx, struct gn_addr dst, const uint8_t *data, size_t len);
	/* The oldest message for this application, of at most GN_FORTH_STRING_MAX bytes,
	 * which is then removed. False if there is none. With `text` NULL it only says
	 * whether there is one. */
	bool (*receive)(void *ctx, struct gn_addr *from, uint8_t *text, size_t *len);
	/* The files of this application, see files.h. */
	void *files;
	int32_t (*lines)(void *files, const struct gn_app_name *file);
	bool (*get_line)(void *files, const struct gn_app_name *file, uint32_t line, uint8_t *text, size_t *len);
	bool (*put_line)(void *files, const struct gn_app_name *file, uint32_t line, const uint8_t *text, size_t len);
	bool (*erase)(void *files, const struct gn_app_name *file);
	bool may_broadcast;
};

struct gn_forth {
	enum gn_forth_error error;
	uint32_t line;                      /* of the source text, where the error is */
	char token[GN_FORTH_NAME_MAX + 1];  /* what was read last, in capitals */
	int64_t wait_until;

	/* Private to forth.c. */
	struct gn_forth_host host;
	int64_t now;
	uint32_t size, here, cells;
	uint32_t texts; /* where they begin */
	uint8_t used[GN_FORTH_MEMORY_MAX / GN_FORTH_TEXTS / GN_FORTH_LINE / 8]; /* lines there */
	uint32_t pc; /* 0: reading the source text */
	uint8_t blocked;
	int pushed_back;
	uint32_t reading; /* this line */

	uint32_t defining, defining_from;
	uint8_t nesting;
	struct {
		uint8_t kind;
		uint32_t start, patch;
	} open[GN_FORTH_NESTING];

	uint8_t depth, calls, loops;
	uint8_t is_string[GN_FORTH_STACK / 8];
	int32_t stack[GN_FORTH_STACK];
	uint32_t call[GN_FORTH_CALLS];
	struct {
		int32_t index, limit;
	} loop[GN_FORTH_LOOPS];

	uint8_t sent; /* how many of sent_at are set */
	int64_t sent_at[GN_FORTH_RATE]; /* oldest first */

	int64_t written; /* when all writes so far will have been paid for */

	uint64_t replaced; /* built-in words that the application has defined anew */
	uint16_t bucket[GN_FORTH_BUCKETS];
	uint16_t tag[GN_FORTH_LINES]; /* number of the line + 1, 0 for none */
	uint16_t dirty;
	uint8_t cache[GN_FORTH_LINES][GN_FORTH_LINE];
	uint8_t text[GN_FORTH_STRING_MAX];
};

/* `size` is a multiple of GN_FORTH_LINE and at most GN_FORTH_MEMORY_MAX. What the
 * memory contains does not matter. */
void gn_forth_init(struct gn_forth *f, const struct gn_forth_host *host, uint32_t size);
/* `now` is milliseconds since boot. Runs at most `steps` words. */
enum gn_forth_status gn_forth_run(struct gn_forth *f, int64_t now, unsigned steps);
/* When the user has had enough. As after GN_FORTH_FAILED, one can go on. */
void gn_forth_stop(struct gn_forth *f);
/* For the user, e.g. "unknown word". */
const char *gn_forth_error_text(enum gn_forth_error error);

#endif
