/* SPDX-License-Identifier: GPL-3.0-only */
/* A stand-in for the clock with a battery, a DS3231M, as somebody who only sees its two wires.
 * It counts with the C library, so not in the way of the driver. */
#ifndef DS3231_H
#define DS3231_H
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

static struct {
	uint8_t reg[19];
	int64_t shown;        /* what reg says, in seconds since 1970 */
	bool scl, sda, holds; /* `sda` is the processor's side of it; `holds`: pulled low by the chip */
	bool gone;
	enum { CLOCK_IDLE, CLOCK_ADDRESS, CLOCK_REGISTER, CLOCK_WRITES, CLOCK_READS } step;
	unsigned bits;
	uint8_t byte, at;
	unsigned long read, written; /* bytes */
} ds3231 = {.scl = true, .sda = true};

static uint8_t ds3231_bcd(int n)
{
	return (uint8_t)(n / 10 * 16 + n % 10);
}

static int ds3231_number(uint8_t bcd)
{
	assert((bcd & 15) < 10 && bcd >> 4 < 10);
	return (bcd >> 4) * 10 + (bcd & 15);
}

/* It has the time in local time, which is all the same to it. */
static void ds3231_show(int64_t seconds)
{
	const time_t t = (time_t)seconds;
	struct tm d;

	gmtime_r(&t, &d);
	ds3231.shown = seconds;
	ds3231.reg[0] = ds3231_bcd(d.tm_sec);
	ds3231.reg[1] = ds3231_bcd(d.tm_min);
	ds3231.reg[2] = ds3231_bcd(d.tm_hour);
	ds3231.reg[3] = (uint8_t)(d.tm_wday ? d.tm_wday : 7);
	ds3231.reg[4] = ds3231_bcd(d.tm_mday);
	ds3231.reg[5] = (uint8_t)(ds3231_bcd(d.tm_mon + 1) | (d.tm_year >= 200 ? 0x80 : 0));
	ds3231.reg[6] = ds3231_bcd(d.tm_year % 100);
}

/* The battery was empty. */
static void ds3231_forget(void)
{
	ds3231_show(946684800); /* 2000-01-01 */
	ds3231.reg[15] = 0x88;
}

static void ds3231_pass(unsigned seconds)
{
	ds3231_show(ds3231.shown + seconds);
}

static void ds3231_set(void)
{
	struct tm d = {.tm_sec = ds3231_number(ds3231.reg[0]), .tm_min = ds3231_number(ds3231.reg[1]),
		       .tm_hour = ds3231_number(ds3231.reg[2]), .tm_mday = ds3231_number(ds3231.reg[4]),
		       .tm_mon = ds3231_number(ds3231.reg[5] & 0x7F) - 1, .tm_year = 100 + ds3231_number(ds3231.reg[6])};

	ds3231.shown = timegm(&d);
	assert(ds3231.reg[3] == (d.tm_wday ? d.tm_wday : 7)); /* timegm() finds it, too */
}

static bool ds3231_sda(void *ctx)
{
	(void)ctx;
	return ds3231.gone || (ds3231.sda && !ds3231.holds);
}

static void ds3231_bit(bool falls)
{
	const bool in = ds3231.sda && !ds3231.holds;

	if (ds3231.step == CLOCK_IDLE) {
		return;
	}
	if (!falls) {
		if (ds3231.bits < 8 && ds3231.step != CLOCK_READS) {
			ds3231.byte = (uint8_t)(ds3231.byte << 1 | in);
		} else if (ds3231.bits == 8 && ds3231.step == CLOCK_READS && in) {
			ds3231.step = CLOCK_IDLE; /* that was enough */
		}
		ds3231.bits++;
		return;
	}
	ds3231.holds = false;
	if (ds3231.bits == 8 && ds3231.step != CLOCK_READS) {
		if (ds3231.step == CLOCK_ADDRESS) {
			if (ds3231.byte >> 1 != 0x68) {
				ds3231.step = CLOCK_IDLE;
				return;
			}
		} else if (ds3231.step == CLOCK_REGISTER) {
			assert(ds3231.byte < 19);
			ds3231.at = ds3231.byte;
		} else {
			ds3231.reg[ds3231.at] = ds3231.byte;
			ds3231.written++;
			if (ds3231.at == 6) {
				ds3231_set();
			}
			ds3231.at = (uint8_t)((ds3231.at + 1) % 19);
		}
		ds3231.holds = true;
	} else if (ds3231.bits == 9) {
		ds3231.bits = 0;
		ds3231.step = ds3231.step != CLOCK_ADDRESS	? ds3231.step == CLOCK_REGISTER ? CLOCK_WRITES : ds3231.step
			      : ds3231.byte & 1			? CLOCK_READS
								: CLOCK_REGISTER;
	}
	if (ds3231.step == CLOCK_READS && ds3231.bits < 8) {
		if (!ds3231.bits) {
			ds3231.byte = ds3231.reg[ds3231.at];
			ds3231.at = (uint8_t)((ds3231.at + 1) % 19);
			ds3231.read++;
		}
		ds3231.holds = !(ds3231.byte >> (7 - ds3231.bits) & 1);
	}
}

static void ds3231_wires(void *ctx, bool scl, bool sda)
{
	(void)ctx;
	if (ds3231.scl && scl && sda != ds3231.sda) {
		if (!ds3231.holds) {
			ds3231.step = sda ? CLOCK_IDLE : CLOCK_ADDRESS;
			ds3231.bits = 0;
		}
	}
	/* The data must not change together with the clock's rising edge. */
	assert(scl == ds3231.scl || sda == ds3231.sda || !ds3231.step);
	const bool changed = scl != ds3231.scl;

	ds3231.scl = scl;
	if (changed && scl) {
		ds3231.sda = sda;
		ds3231_bit(false);
	} else if (changed) {
		ds3231_bit(true);
		ds3231.sda = sda;
	} else {
		ds3231.sda = sda;
	}
}

#endif
