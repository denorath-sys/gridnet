/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The Main Board's clock with a battery of its own, a DS3231M on two wires. Plain C99, no
 * RTOS, no allocation.
 *
 * It moves the wires itself: they are used once in a minute, and Zephyr's driver waits for ever if
 * the chip holds one. Power can fail in the middle of a transfer; the chip, on its battery, then
 * waits for the rest of it, and is let go on here first.
 */
#ifndef GRIDNET_CLOCK_H
#define GRIDNET_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

struct gn_clock_host {
	void *ctx;
	/* Open drain: high is let go. Afterwards at least 1.3 us have to pass. */
	void (*wires)(void *ctx, bool scl, bool sda);
	bool (*sda)(void *ctx);
};

/* Seconds since 1970 in local time; 0 if it has not been set since its battery was empty.
 * False if it does not answer. */
bool gn_clock_get(const struct gn_clock_host *host, uint32_t *time);
/* From 2026 to 2099. */
bool gn_clock_set(const struct gn_clock_host *host, uint32_t time);

#endif
