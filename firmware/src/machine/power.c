/* SPDX-License-Identifier: GPL-3.0-only */
#include "power.h"

#define HOLD 1500 /* ms; a touch in a bag must not do it */
#define TOUCH 40 /* less is the contact bouncing */
#define LOOK 1000
#define NO_CELL 2000 /* mV: below this there is none, or its own protection has cut it off */
#define EMPTY 3300   /* mV: some 3 % are left, enough for months of lying about */
#define EMPTY_FOR 10000
/* While the charger drives its current through the cell's resistance, it looks fuller. */
#define CHARGING 80

/* Of a lithium-ion cell at a small load, for 0 %, 10 % and so on. */
static const uint16_t curve[] = {3300, 3600, 3690, 3740, 3770, 3800, 3850, 3910, 3980, 4060, 4150};

static uint8_t percent(uint32_t mv)
{
	unsigned i = 0;

	if (mv <= curve[0]) {
		return 0;
	}
	while (i < 10 && mv >= curve[i + 1]) {
		i++;
	}
	if (i == 10) {
		return 100;
	}
	return (uint8_t)(i * 10 + (2 * (mv - curve[i]) >= (uint32_t)(curve[i + 1] - curve[i]) ? 5 : 0));
}

static void look(struct gn_power *p, const struct gn_power_host *host, bool first)
{
	const unsigned mv = host->battery(host->ctx);
	const bool cable = host->cable(host->ctx);
	uint8_t now;

	if (mv < NO_CELL) {
		p->percent = GN_POWER_UNKNOWN;
		p->cable = cable;
		p->level = 0;
		return;
	}
	p->level = p->level ? p->level - p->level / 8 + mv : 8 * mv;
	now = percent(p->level / 8 - (cable ? CHARGING : 0));
	/* What the screens show does not swing to and fro: without a cable it only falls. */
	if (first || cable != p->cable || p->percent == GN_POWER_UNKNOWN || (cable ? now > p->percent : now < p->percent)) {
		p->percent = now;
	}
	p->cable = cable;
}

void gn_power_init(struct gn_power *p, const struct gn_power_host *host, int64_t now)
{
	*p = (struct gn_power){.look_at = now + LOOK, .down_at = now, .empty_at = now};
	look(p, host, true);
}

enum gn_power_end gn_power_run(struct gn_power *p, const struct gn_power_host *host, int64_t now, bool *changed)
{
	const uint8_t percent_was = p->percent;
	const bool cable_was = p->cable;
	enum gn_power_end end = GN_POWER_ON;

	if (!host->button(host->ctx)) {
		end = p->armed && now - p->down_at >= TOUCH && p->down ? GN_POWER_TOUCHED : end;
		p->down = false;
		p->armed = true; /* it is no longer the press that has switched it on */
		p->down_at = now;
	} else if (p->armed && now - p->down_at >= HOLD) {
		return GN_POWER_BUTTON;
	} else {
		p->down = true;
	}
	if (now >= p->look_at) {
		p->look_at = now + LOOK;
		look(p, host, false);
	}
	*changed = p->percent != percent_was || p->cable != cable_was;
	if (p->cable || !p->level || p->level / 8 >= EMPTY) {
		p->empty_at = now;
	}
	return now - p->empty_at >= EMPTY_FOR ? GN_POWER_EMPTY : end;
}
