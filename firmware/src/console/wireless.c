/* SPDX-License-Identifier: GPL-3.0-only */
#include "wireless.h"

#include <string.h>

#define SEEK_FOR 180000 /* ms: the main processor may have forgotten that we seek */
#define PAIR_FOR 90000  /* longer than Bluetooth allows for all of it */

static void go(struct gn_wireless *w, enum gn_keys_step step)
{
	w->step = (uint8_t)step;
	w->host.changed(w->host.ctx);
}

static bool busy(const struct gn_wireless *w)
{
	return w->step == GN_KEYS_SEEKING || w->step == GN_KEYS_ASKING || w->step == GN_KEYS_CODE;
}

void gn_wireless_init(struct gn_wireless *w, const struct gn_wireless_host *host)
{
	memset(w, 0, sizeof(*w));
	w->host = *host;
}

void gn_wireless_run(struct gn_wireless *w, int64_t now)
{
	if (busy(w) && now >= w->until) {
		gn_wireless_stop(w);
	}
	gn_hid_run(&w->hid, now, w->host.key, w->host.ctx);
}

int64_t gn_wireless_next(const struct gn_wireless *w)
{
	const int64_t at = gn_hid_next(&w->hid);

	return busy(w) && w->until < at ? w->until : at;
}

/* --------------------------------- the user ------------------------------- */

void gn_wireless_seek(struct gn_wireless *w, int64_t now)
{
	w->found.count = 0;
	w->until = now + SEEK_FOR;
	w->host.seek(w->host.ctx);
	go(w, GN_KEYS_SEEKING);
}

bool gn_wireless_choose(struct gn_wireless *w, const uint8_t id[GN_FOUND_ID], int64_t now)
{
	if (w->step != GN_KEYS_SEEKING) {
		return false;
	}
	w->until = now + PAIR_FOR;
	w->host.choose(w->host.ctx, id);
	go(w, GN_KEYS_ASKING);
	return true;
}

void gn_wireless_stop(struct gn_wireless *w)
{
	w->found.count = 0;
	if (w->step != GN_KEYS_NONE) {
		w->host.stop(w->host.ctx);
		go(w, GN_KEYS_NONE);
	}
}

void gn_wireless_forget(struct gn_wireless *w)
{
	w->paired = w->here = false;
	w->found.count = 0;
	gn_hid_init(&w->hid, NULL);
	w->host.forget(w->host.ctx);
	go(w, GN_KEYS_NONE);
}

enum gn_keys_step gn_wireless_state(const struct gn_wireless *w)
{
	return w->step != GN_KEYS_NONE ? (enum gn_keys_step)w->step : w->here ? GN_KEYS_HERE : w->paired ? GN_KEYS_AWAY : GN_KEYS_NONE;
}

/* -------------------------------- Bluetooth ------------------------------- */

void gn_wireless_found(struct gn_wireless *w, const uint8_t id[GN_FOUND_ID], int8_t strength)
{
	if (w->step == GN_KEYS_SEEKING && gn_found_add(&w->found, id, false, strength)) {
		w->host.changed(w->host.ctx);
	}
}

void gn_wireless_code(struct gn_wireless *w, uint32_t code)
{
	if (w->step == GN_KEYS_ASKING) { /* or it was too late */
		w->code = code;
		go(w, GN_KEYS_CODE);
	}
}

void gn_wireless_step(struct gn_wireless *w, enum gn_keys_step step)
{
	gn_hid_init(&w->hid, NULL);
	w->here = false;
	if (step == GN_KEYS_NONE || step == GN_KEYS_AWAY) {
		w->paired = step == GN_KEYS_AWAY;
		w->host.changed(w->host.ctx);
	} else if (busy(w)) {
		go(w, step);
	}
}

void gn_wireless_here(struct gn_wireless *w, const struct gn_hid_map *map)
{
	gn_hid_init(&w->hid, map);
	w->paired = w->here = true;
	/* If somebody is still seeking, it is the one that we had. */
	go(w, w->step == GN_KEYS_SEEKING ? GN_KEYS_SEEKING : GN_KEYS_NONE);
}

void gn_wireless_report(struct gn_wireless *w, uint8_t report, const uint8_t *data, size_t len, int64_t now)
{
	if (w->here) {
		gn_hid_report(&w->hid, report, data, len, now, w->host.key, w->host.ctx);
	}
}
