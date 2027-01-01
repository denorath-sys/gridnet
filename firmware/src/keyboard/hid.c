/* SPDX-License-Identifier: GPL-3.0-only */
#include "hid.h"

#include <string.h>

#include "../ui/ui.h"

/* As with our own keyboard. */
#define REPEAT_AFTER 400
#define REPEAT_EVERY 50

/* ------------------------------ its description --------------------------- */

#define KEYS 7 /* the usage page */
#define USAGES 16
#define REPORTS 16
#define PUSHED 4

struct global {
	uint32_t page, size, count;
	int32_t lowest;
	uint8_t report;
};

struct local {
	uint32_t usage[USAGES];
	uint8_t usages;
	bool range;
	uint32_t from, to;
};

static uint32_t with_page(const struct global *g, uint32_t value, unsigned size)
{
	return size == 4 ? value : g->page << 16 | value;
}

static void add(struct gn_hid_map *m, const struct global *g, bool list, uint32_t at, uint32_t usage, uint32_t count)
{
	const int32_t first = (int32_t)(usage & 0xFFFF) - (list ? g->lowest : 0);
	struct gn_hid_field *f = m->count ? &m->field[m->count - 1] : NULL;

	if (usage >> 16 != KEYS || at > UINT16_MAX || first < -255 || first > 255) {
		return;
	}
	if (f && !list && !f->list && count == 1 && f->report == g->report && f->size == g->size && f->count < UINT8_MAX &&
	    f->at + (uint32_t)f->count * f->size == at && f->first + f->count == first) {
		f->count++; /* they are listed one by one */
	} else if (m->count < GN_HID_FIELDS) {
		m->field[m->count++] = (struct gn_hid_field){g->report, list, (uint8_t)g->size, (uint8_t)count, (uint16_t)at,
							     (int16_t)first};
	}
}

static void input(struct gn_hid_map *m, const struct global *g, const struct local *l, uint32_t flags, uint32_t at)
{
	if (flags & 1 || !g->size || g->size > 16 || !g->count) {
		return; /* only filling, or no keys */
	}
	if (!(flags & 2)) {
		if (l->range || l->usages) {
			add(m, g, true, at, l->range ? l->from : l->usage[0], g->count < UINT8_MAX ? g->count : UINT8_MAX);
		}
	} else if (l->range && l->to >= l->from) {
		const uint32_t there = l->to - l->from < UINT8_MAX ? l->to - l->from + 1 : UINT8_MAX;

		add(m, g, false, at, l->from, there < g->count ? there : g->count);
	} else {
		for (uint32_t i = 0; i < l->usages && i < g->count; i++) {
			add(m, g, false, at + i * g->size, l->usage[i], 1);
		}
	}
}

bool gn_hid_read(struct gn_hid_map *m, const uint8_t *p, size_t len)
{
	const uint8_t *const end = p + len;
	struct global g = {0}, pushed[PUSHED];
	struct local l = {0};
	struct {
		uint8_t report;
		uint32_t bits;
	} so_far[REPORTS];
	unsigned depth = 0, reports = 0;

	memset(m, 0, sizeof(*m));
	while (p < end) {
		const uint8_t what = *p++;
		const unsigned size = (what & 3) == 3 ? 4 : what & 3;
		uint32_t v = 0;
		int32_t s;

		if (what == 0xFE) { /* a long one: nobody has ever defined any */
			if (end - p < 2 || end - p < 2 + p[0]) {
				break;
			}
			p += 2 + p[0];
			continue;
		}
		if ((size_t)(end - p) < size) {
			break;
		}
		for (unsigned i = 0; i < size; i++) {
			v |= (uint32_t)*p++ << 8 * i;
		}
		s = size == 1 ? (int8_t)v : size == 2 ? (int16_t)v : (int32_t)v;
		switch (what & 0xFC) {
		case 0x04:
			g.page = v & 0xFFFF;
			break;
		case 0x14:
			g.lowest = s > -256 && s < 256 ? s : 256; /* 256 is refused in add() */
			break;
		case 0x74:
			g.size = v;
			break;
		case 0x84:
			g.report = (uint8_t)v;
			break;
		case 0x94:
			g.count = v;
			break;
		case 0xA4:
			if (depth == PUSHED) {
				return false;
			}
			pushed[depth++] = g;
			break;
		case 0xB4:
			if (!depth) {
				return false;
			}
			g = pushed[--depth];
			break;
		case 0x08:
			if (l.usages < USAGES) {
				l.usage[l.usages++] = with_page(&g, v, size);
			}
			break;
		case 0x18:
			l.from = with_page(&g, v, size);
			break;
		case 0x28:
			l.to = with_page(&g, v, size);
			l.range = true;
			break;
		case 0x80:
			{
				unsigned i = 0;

				while (i < reports && so_far[i].report != g.report) {
					i++;
				}
				if (i == REPORTS || g.size > 0xFFFF || g.count > 0xFFFF) {
					return false;
				}
				if (i == reports) {
					so_far[i].report = g.report;
					so_far[i].bits = 0;
					reports++;
				}
				input(m, &g, &l, v, so_far[i].bits);
				so_far[i].bits += g.size * g.count;
				if (so_far[i].bits > 0xFFFF) {
					return m->count > 0; /* longer than any report can be */
				}
			}
			memset(&l, 0, sizeof(l));
			break;
		case 0x90: /* output, feature, collection, its end */
		case 0xB0:
		case 0xA0:
		case 0xC0:
			memset(&l, 0, sizeof(l));
			break;
		default:
			break;
		}
	}
	return m->count > 0;
}

/* ---------------------------------- layout -------------------------------- */

enum {
	ENTER = 0x28, ESCAPE, BACKSPACE, TAB, CAPS_LOCK = 0x39, F1, F2, F3, RIGHT = 0x4F, LEFT, DOWN, UP, FIRST_ON_PAD = 0x54,
	ENTER_ON_PAD = 0x58, LAST_ON_PAD = 0x63, BESIDE_SHIFT = 0x64, CTRL = 0xE0, SHIFT, ALT, WINDOWS, RIGHT_CTRL, RIGHT_SHIFT,
	ALT_GR, RIGHT_WINDOWS,
};

/* Turkish Q: alone, with Shift, with AltGr. The names of the keys are those of an American one.
 * What the display does not have (docs/screens.md) is left out. */
static const uint16_t letters[][3] = {
	{'a', 'A', 0xE6}, {'b', 'B'}, {'c', 'C'}, {'d', 'D'}, {'e', 'E'}, {'f', 'F'}, {'g', 'G'}, {'h', 'H'}, /* æ */
	{0x131, 'I', 'i'}, {'j', 'J'}, {'k', 'K'}, {'l', 'L'}, {'m', 'M'}, {'n', 'N'}, {'o', 'O'}, {'p', 'P'},
	{'q', 'Q', '@'}, {'r', 'R'}, {'s', 'S', 0xDF}, {'t', 'T'}, {'u', 'U'}, {'v', 'V'}, {'w', 'W'}, {'x', 'X'}, /* ß */
	{'y', 'Y'}, {'z', 'Z'},
	{'1', '!', '>'}, {'2', '\'', 0xA3}, {'3', '^', '#'}, {'4', '+', '$'}, {'5', '%', 0xBD}, /* £ ½ */
	{'6', '&'}, {'7', '/', '{'}, {'8', '(', '['}, {'9', ')', ']'}, {'0', '=', '}'},
	{GN_KEY_ENTER, GN_KEY_ENTER}, {GN_KEY_ESCAPE, GN_KEY_ESCAPE}, {GN_KEY_BACKSPACE, GN_KEY_BACKSPACE},
	{GN_KEY_TAB, GN_KEY_TAB}, {' ', ' ', ' '},
	{'*', '?', '\\'}, {'-', '_', '|'}, {0x11F, 0x11E, 0xA8}, {0xFC, 0xDC, '~'}, /* - = [ ] */
	{',', ';', '`'}, {',', ';', '`'}, {0x15F, 0x15E, 0xB4}, {'i', 0x130, '\''}, /* \ # ; ' */
	{'"', 0xE9, '<'}, {0xF6, 0xD6}, {0xE7, 0xC7}, {'.', ':'}, /* ` , . / */
};
static const char pad[] = "/*-+ 1234567890,"; /* with Num Lock, always */

static bool is_letter(uint32_t c)
{
	return (c >= 'a' && c <= 'z') || c == 0xE6 || c == 0xE7 || c == 0xF6 || c == 0xFC || c == 0x11F || c == 0x131 || c == 0x15F;
}

static bool is_down(const struct gn_hid *h, unsigned key)
{
	uint8_t any = 0;

	for (unsigned i = 0; i < h->map.count; i++) {
		any |= h->down[i][key / 8];
	}
	return any >> key % 8 & 1;
}

static uint32_t meaning(const struct gn_hid *h, unsigned key)
{
	const bool shift = is_down(h, SHIFT) || is_down(h, RIGHT_SHIFT);

	/* With these it would be a command of some computer. */
	if (is_down(h, CTRL) || is_down(h, ALT) || is_down(h, WINDOWS) || is_down(h, RIGHT_CTRL) || is_down(h, RIGHT_WINDOWS)) {
		return 0;
	}
	if (key >= 4 && key < 4 + sizeof(letters) / sizeof(letters[0])) {
		const uint16_t *const c = letters[key - 4];

		return c[is_down(h, ALT_GR) ? 2 : shift != (h->capitals && is_letter(c[0]))];
	}
	if (key >= FIRST_ON_PAD && key <= LAST_ON_PAD) {
		return key == ENTER_ON_PAD ? GN_KEY_ENTER : (uint8_t)pad[key - FIRST_ON_PAD];
	}
	switch (key) {
	case BESIDE_SHIFT:
		return is_down(h, ALT_GR) ? '|' : shift ? '>' : '<';
	case UP:
		return GN_KEY_UP;
	case DOWN:
		return GN_KEY_DOWN;
	case LEFT:
		return GN_KEY_LEFT;
	case RIGHT:
		return GN_KEY_RIGHT;
	case F1:
		return GN_KEY_LIGHT;
	case F2:
		return GN_KEY_DARKER;
	case F3:
		return GN_KEY_BRIGHTER;
	default:
		return 0;
	}
}

static bool can_repeat(uint32_t c)
{
	return c == GN_KEY_BACKSPACE || (c >= GN_KEY_UP && c <= GN_KEY_RIGHT) || c == GN_KEY_DARKER || c == GN_KEY_BRIGHTER;
}

/* --------------------------------- reports -------------------------------- */

static uint32_t bits(const uint8_t *data, size_t len, uint32_t at, unsigned count)
{
	uint32_t v = 0;

	for (unsigned i = 0; i < count; i++, at++) {
		v |= at / 8 < len ? (uint32_t)(data[at / 8] >> at % 8 & 1) << i : 0;
	}
	return v;
}

/* Which key it is, or 0. */
static unsigned key_at(const struct gn_hid_field *f, unsigned i, const uint8_t *data, size_t len)
{
	const uint32_t v = bits(data, len, f->at + (uint32_t)i * f->size, f->size);
	const int32_t key = f->first + (int32_t)(f->list ? v : i);

	return (v || f->list) && key > 0 && key < 256 ? (unsigned)key : 0;
}

void gn_hid_init(struct gn_hid *h, const struct gn_hid_map *map)
{
	memset(h, 0, sizeof(*h));
	if (map) {
		h->map = *map;
	}
}

void gn_hid_report(struct gn_hid *h, uint8_t report, const uint8_t *data, size_t len, int64_t now, gn_hid_key *key, void *ctx)
{
	uint8_t before[32];

	for (unsigned i = 0; i < h->map.count; i++) {
		const struct gn_hid_field *f = &h->map.field[i];

		for (unsigned k = 0; f->report == report && f->list && k < f->count; k++) {
			const unsigned what = key_at(f, k, data, len);

			if (what && what < 4) {
				return; /* so many are down that it does not know which */
			}
		}
	}
	memset(before, 0, sizeof(before));
	for (unsigned i = 0; i < h->map.count; i++) {
		for (unsigned k = 0; k < sizeof(before); k++) {
			before[k] |= h->down[i][k];
		}
	}
	/* All first, as Shift can be behind the letter. */
	for (unsigned i = 0; i < h->map.count; i++) {
		const struct gn_hid_field *f = &h->map.field[i];

		if (f->report != report) {
			continue;
		}
		memset(h->down[i], 0, sizeof(h->down[i]));
		for (unsigned k = 0; k < f->count; k++) {
			const unsigned what = key_at(f, k, data, len);

			h->down[i][what / 8] |= (uint8_t)(what ? 1u << what % 8 : 0);
		}
	}
	if (h->repeats && !is_down(h, h->last)) {
		h->repeats = 0;
	}
	for (unsigned i = 0; i < h->map.count; i++) {
		const struct gn_hid_field *f = &h->map.field[i];

		for (unsigned k = 0; f->report == report && k < f->count; k++) {
			const unsigned what = key_at(f, k, data, len);
			uint32_t c;

			if (!what || before[what / 8] >> what % 8 & 1) {
				continue;
			}
			before[what / 8] |= (uint8_t)(1u << what % 8);
			h->capitals ^= what == CAPS_LOCK;
			c = meaning(h, what);
			if (c) {
				h->last = (uint8_t)what;
				h->repeats = can_repeat(c) ? c : 0;
				h->repeat_at = now + REPEAT_AFTER;
				key(ctx, c, false);
			}
		}
	}
}

void gn_hid_run(struct gn_hid *h, int64_t now, gn_hid_key *key, void *ctx)
{
	if (h->repeats && now >= h->repeat_at) {
		h->repeat_at = now + REPEAT_EVERY;
		key(ctx, h->repeats, true);
	}
}

int64_t gn_hid_next(const struct gn_hid *h)
{
	return h->repeats ? h->repeat_at : INT64_MAX;
}
