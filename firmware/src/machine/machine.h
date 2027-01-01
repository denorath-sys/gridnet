/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The Terminal's main processor: what joins its screens, keyboard, display, archive,
 * applications and the ESP32-C3. Plain C99, no RTOS, no allocation. What touches the
 * hardware is in firmware/terminal.
 *
 *     gn_machine_init(&m, &host, now);
 *     for (;;) {
 *             for each byte of the two UARTs: gn_machine_radio(), gn_machine_keyboard()
 *             next = gn_machine_run(&m, now);
 *             sleep until `next` or until a byte arrives
 *     }
 *
 * All of it is one task, as the archive needs it that way. A byte can wait for up to half a
 * second, while a message is being stored.
 */
#ifndef GRIDNET_MACHINE_H
#define GRIDNET_MACHINE_H

#include "../display/display.h"
#include "../keyboard/keyboard.h"
#include "../ui/ui.h"
#include "clock.h"
#include "power.h"

struct gn_machine_host {
	void *ctx;
	void (*to_radio)(void *ctx, const uint8_t *data, size_t len);
	/* Its EN line: held low, or let go. */
	void (*reset_radio)(void *ctx, bool active);
	void (*key_light)(void *ctx, bool on);
	void (*ring)(void *ctx, unsigned loudness); /* from 1 to GN_LOUDEST; returns at once */
	/* The file system. A chip that is empty is formatted; one that holds something is
	 * only if `erase`, because all messages are lost then. */
	bool (*mount)(void *ctx, bool erase);
	const struct gn_fs *files;
	struct gn_apps_host apps;
	struct gn_display_host display;
	struct gn_clock_host clock;
	struct gn_power_host power;
};

/* All private to machine.c. */
struct gn_machine {
	const struct gn_machine_host *host;
	int64_t now;

	bool works; /* the file system does; otherwise only the display and the keyboard are in use */
	uint8_t typed; /* of the word that erases it */

	bool mismatch; /* the ESP32-C3 has firmware we cannot talk with */
	bool pulling;
	uint8_t pulls;
	int64_t pull_at;
	int64_t radio_at;
	int64_t display_at;
	int64_t clock_at;
	uint32_t time;     /* at that time, or 0 */
	bool key_light;
	/* The display goes dark when nobody is there. */
	bool dark, dim, day;
	bool ignore; /* a key that is held down: it only made light */
	uint8_t level;
	int64_t touched_at, until, call_at, ring_at;
	int64_t stranger_at, stranger_wait; /* when one may make light and sound again */
	uint32_t letters; /* the number of the newest that is known here */

	bool leaving; /* it switches off */
	int64_t off_at;

	struct gn_power power;
	struct gn_display display;
	struct gn_keyboard keyboard;
	struct gn_screen screen;
	struct gn_archive archive;
	struct gn_post post;
	struct gn_contacts contacts;
	struct gn_apps apps;
	struct gn_ui ui;
};

/* `host` has to stay where it is. */
void gn_machine_init(struct gn_machine *m, const struct gn_machine_host *host, int64_t now);
void gn_machine_radio(struct gn_machine *m, uint8_t byte, int64_t now);
void gn_machine_keyboard(struct gn_machine *m, uint8_t byte, int64_t now);
/* Does what is due. Returns when to come back at the latest; `now` if at once. */
int64_t gn_machine_run(struct gn_machine *m, int64_t now);

#endif
