/* SPDX-License-Identifier: GPL-3.0-only */
#include "archive.h"

#include <string.h>

enum { ENTRY = 20, HEAD = 28 };
enum { STRANGER = 0x80 }; /* in the entry, with `pending` */

static const char index_path[] = "/lfs/mail/index";
static const uint8_t calls[8] = {0xFF, 0xFF, 0xFF, 0xFF}, strange_calls[8] = {0xFF, 0xFF, 0xFF, 0};

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++) {
		p[i] = (uint8_t)(v >> 8 * i);
	}
}

/* --------------------------------- places --------------------------------- */

struct where {
	char path[16];
	uint32_t at;
};

static struct where place_at(uint8_t box, unsigned place)
{
	static const char hex[] = "0123456789ABCDEF";
	struct where w = {"/lfs/mail/0/00", place % GN_PLACES_IN_PART * GN_PLACE_SIZE};

	w.path[10] = hex[box / 16];
	w.path[12] = hex[box % 16];
	w.path[13] = hex[place / GN_PLACES_IN_PART];
	return w;
}

static void pack(const struct gn_letter *l, uint8_t *p)
{
	memset(p, 0, HEAD);
	put32(p, l->number);
	memcpy(p + 4, l->who.b, GN_ADDR_SIZE);
	put32(p + 8, l->time);
	put32(p + 12, l->id);
	put32(p + 16, l->seq);
	p[20] = l->type;
	p[21] = l->trust;
	p[22] = l->state;
	p[23] = l->is_signed;
	p[24] = l->len;
}

/* Its head, or with `all` also the text, to a->place. False if that cannot be read.
 * Where nothing has been written yet, the state is GN_LETTER_NONE. */
static bool look(struct gn_archive *a, uint8_t box, unsigned place, struct gn_letter *l, bool all)
{
	const struct where w = place_at(box, place);
	const uint8_t *p = a->place;

	memset(l, 0, sizeof(*l));
	l->box = box;
	l->place = (uint8_t)place;
	if (!a->fs.read(a->fs.ctx, w.path, w.at, a->place, all ? GN_PLACE_SIZE : HEAD)) {
		int32_t size = a->fs.size(a->fs.ctx, w.path);

		return size == -1 || (size >= 0 && (uint32_t)size <= w.at);
	}
	l->number = get32(p);
	memcpy(l->who.b, p + 4, GN_ADDR_SIZE);
	l->time = get32(p + 8);
	l->id = get32(p + 12);
	l->seq = get32(p + 16);
	l->type = p[20];
	l->trust = p[21];
	l->state = p[22];
	l->is_signed = p[23];
	l->len = p[24] < GN_LETTER_MAX ? p[24] : GN_LETTER_MAX;
	return true;
}

static bool is_pending(const struct gn_letter *l)
{
	return l->state == GN_LETTER_UNSENT || l->state == GN_LETTER_SENT;
}

/* ---------------------------------- index --------------------------------- */

static bool is_free(const struct gn_box *b)
{
	static const uint8_t none[8];

	return !memcmp(b->key, none, sizeof(none));
}

static bool store_entry(struct gn_archive *a, unsigned box, const struct gn_box *b)
{
	uint8_t e[ENTRY];

	memcpy(e, b->key, 8);
	put32(e + 8, b->last);
	e[12] = b->next;
	e[13] = b->count;
	e[14] = b->unread;
	e[15] = (uint8_t)(b->pending | (b->stranger ? STRANGER : 0));
	put32(e + 16, a->seq);
	if (!a->fs.write(a->fs.ctx, index_path, box * ENTRY, e, ENTRY)) {
		return false;
	}
	a->box[box] = *b;
	return true;
}

/* Where the next letter goes: the oldest place, but not over one that has not left
 * yet. `old` is what is there. GN_PLACES if there is none or it cannot be read. */
static unsigned next_place(struct gn_archive *a, uint8_t box, struct gn_letter *old)
{
	const struct gn_box *b = &a->box[box];

	for (unsigned i = 0; i < GN_PLACES; i++) {
		unsigned place = (b->next + i) % GN_PLACES;

		if (!look(a, box, place, old, false)) {
			return GN_PLACES;
		}
		if (b->count < GN_PLACES || old->number > b->last || old->state != GN_LETTER_UNSENT) {
			return place;
		}
	}
	return GN_PLACES;
}

/* The entry once `l` is in its place. */
static struct gn_box with(const struct gn_box *before, const struct gn_letter *l, const struct gn_letter *old)
{
	struct gn_box b = *before;
	unsigned steps = ((unsigned)l->place + GN_PLACES - b.next) % GN_PLACES + 1u;

	if (b.count == GN_PLACES && old->state == GN_LETTER_SENT && b.pending) {
		b.pending--;
	}
	b.next = (uint8_t)((l->place + 1) % GN_PLACES);
	b.count = (uint8_t)(b.count + steps < GN_PLACES ? b.count + steps : GN_PLACES);
	b.unread = (uint8_t)(l->state != GN_LETTER_RECEIVED ? 0 :
			     b.unread + steps < GN_PLACES   ? b.unread + steps :
							      GN_PLACES);
	b.pending = (b.pending + (unsigned)is_pending(l)) & 0x7Fu;
	b.last = l->number;
	return b;
}

static bool add(struct gn_archive *a, uint8_t box, struct gn_letter *l, const uint8_t *text)
{
	struct gn_letter old;
	struct gn_box b;
	struct where w;
	unsigned place = next_place(a, box, &old);

	if (place == GN_PLACES) {
		return false;
	}
	l->box = box;
	l->place = (uint8_t)place;
	l->number = a->number + 1;
	memset(a->place, 0, sizeof(a->place));
	pack(l, a->place);
	memcpy(a->place + HEAD, text, l->len);
	w = place_at(box, place);
	b = with(&a->box[box], l, &old);
	if (!a->fs.write(a->fs.ctx, w.path, w.at, a->place, GN_PLACE_SIZE) || !store_entry(a, box, &b)) {
		return false;
	}
	a->number = l->number;
	a->unsent = (uint8_t)(a->unsent + (l->state == GN_LETTER_UNSENT));
	return true;
}

/* Count what has no outcome yet. */
static bool recount(struct gn_archive *a, uint8_t box)
{
	struct gn_box b = a->box[box];
	struct gn_letter l;
	uint8_t pending = 0;

	for (unsigned i = 0; pending < b.pending && i < b.count; i++) {
		if (!look(a, box, (b.next + GN_PLACES - 1u - i) % GN_PLACES, &l, false)) {
			return false;
		}
		pending = (uint8_t)(pending + is_pending(&l));
		a->unsent = (uint8_t)(a->unsent + (l.state == GN_LETTER_UNSENT));
		if (l.state != GN_LETTER_RECEIVED && l.seq > a->seq) {
			a->seq = l.seq;
		}
	}
	a->box[box].pending = pending & 0x7Fu;
	return true;
}

bool gn_archive_load(struct gn_archive *a, const struct gn_fs *fs)
{
	int32_t size;

	memset(a, 0, sizeof(*a));
	a->fs = *fs;
	size = fs->size(fs->ctx, index_path);
	if (size == -2) {
		return false;
	}
	/* The first time, zeros for all: at once, as each write may erase a block. */
	for (uint32_t at = size < 0 ? 0 : (uint32_t)size / ENTRY * ENTRY, len; at < GN_BOXES * ENTRY; at += len) {
		len = GN_BOXES * ENTRY - at < sizeof(a->box) ? GN_BOXES * ENTRY - at : sizeof(a->box);
		if (!fs->write(fs->ctx, index_path, at, (const uint8_t *)a->box, len)) {
			return false;
		}
	}
	for (unsigned i = 0; i < GN_BOXES; i++) {
		struct gn_box *b = &a->box[i];
		const unsigned at_once = sizeof(a->place) / ENTRY; /* as finding a file takes long */
		const uint8_t *e = a->place + i % at_once * ENTRY;

		if (i % at_once == 0 &&
		    !fs->read(fs->ctx, index_path, i * ENTRY, a->place,
			      (GN_BOXES - i < at_once ? GN_BOXES - i : at_once) * ENTRY)) {
			return false;
		}
		memcpy(b->key, e, 8);
		b->last = get32(e + 8);
		b->next = e[12] % GN_PLACES;
		b->count = e[13] < GN_PLACES ? e[13] : GN_PLACES;
		b->unread = e[14] < b->count ? e[14] : b->count;
		b->pending = e[15] & 0x7Fu;
		b->stranger = (unsigned)e[15] >> 7 & 1u;
		a->number = b->last > a->number ? b->last : a->number;
		a->seq = get32(e + 16) > a->seq ? get32(e + 16) : a->seq;
	}
	for (uint8_t i = 0; i < GN_BOXES; i++) {
		struct gn_letter l, none = {0};

		if (is_free(&a->box[i])) {
			continue;
		}
		/* Was the power cut between the letter and the index? */
		if (next_place(a, i, &l) == GN_PLACES) {
			return false;
		}
		if (l.state != GN_LETTER_NONE && l.number > a->number) {
			struct gn_box b = with(&a->box[i], &l, &none);

			if (!store_entry(a, i, &b)) {
				return false;
			}
			a->number = l.number;
		}
	}
	for (uint8_t i = 0; i < GN_BOXES; i++) {
		if (!recount(a, i)) {
			return false;
		}
	}
	return true;
}

/* ---------------------------------- boxes --------------------------------- */

static uint8_t find(const struct gn_archive *a, const uint8_t key[8], unsigned from, unsigned to, bool stranger)
{
	for (unsigned i = from; i < to; i++) {
		if (!memcmp(a->box[i].key, key, 8) && (from != GN_BOX_APPS || a->box[i].stranger == stranger)) {
			return (uint8_t)i;
		}
	}
	return GN_NO_BOX;
}

uint8_t gn_archive_find(const struct gn_archive *a, struct gn_addr who)
{
	uint8_t key[8] = {0};

	memcpy(key, who.b, GN_ADDR_SIZE);
	return !memcmp(key, calls, 8) ? GN_BOX_CALLS : find(a, key, GN_BOX_PEOPLE, GN_BOXES, false);
}

/* Which box to give up for a new one: rather a stranger's, rather one that has been
 * read, rather the oldest, and none that waits for an outcome. */
static uint8_t give_up(const struct gn_archive *a, unsigned from, unsigned to, bool strangers_only)
{
	uint8_t found = GN_NO_BOX;
	uint64_t least = UINT64_MAX;

	for (unsigned i = from; i < to; i++) {
		const struct gn_box *b = &a->box[i];
		uint64_t value = (uint64_t)!b->stranger << 33 | (uint64_t)(b->unread > 0) << 32 | b->last;

		if (!b->pending && (b->stranger || !strangers_only) && value < least) {
			least = value;
			found = (uint8_t)i;
		}
	}
	return found;
}

/* The box with this key, made if there is none. GN_NO_BOX if that fails. */
static uint8_t box_for(struct gn_archive *a, const uint8_t key[8], unsigned from, unsigned to, bool stranger)
{
	uint8_t box = find(a, key, from, to, stranger);
	struct gn_box b = {{0}, a->number, 0, 0, 0, 0, 0};
	unsigned strangers = 0;

	if (box != GN_NO_BOX) {
		if (a->box[box].stranger && !stranger) { /* not any more */
			b = a->box[box];
			b.stranger = 0;
			return store_entry(a, box, &b) ? box : GN_NO_BOX;
		}
		return box;
	}
	for (unsigned i = from; i < to; i++) {
		if (is_free(&a->box[i])) {
			box = box == GN_NO_BOX ? (uint8_t)i : box;
		} else {
			strangers += a->box[i].stranger;
		}
	}
	if (from == GN_BOX_PEOPLE && stranger && strangers >= GN_MAX_STRANGERS) {
		box = give_up(a, from, to, true);
	} else if (box == GN_NO_BOX) {
		box = give_up(a, from, to, false);
	}
	if (box == GN_NO_BOX) {
		return box;
	}
	memcpy(b.key, key, 8);
	b.stranger = stranger;
	/* What is still in its places has lower numbers, so it does not count. */
	return store_entry(a, box, &b) ? box : GN_NO_BOX;
}

/* Has this very letter been stored? Then it is the last that was received there. */
static bool is_there(struct gn_archive *a, uint8_t box, const struct gn_letter *l, bool *error)
{
	struct gn_letter old;

	if (box == GN_NO_BOX || !l->id) {
		return false;
	}
	for (unsigned i = 0; i < a->box[box].count; i++) {
		if (!look(a, box, (a->box[box].next + GN_PLACES - 1u - i) % GN_PLACES, &old, false)) {
			*error = true;
			return false;
		}
		if (old.state == GN_LETTER_RECEIVED) {
			return old.id == l->id && old.seq == l->seq && !memcmp(old.who.b, l->who.b, GN_ADDR_SIZE);
		}
	}
	return false;
}

bool gn_archive_receive(struct gn_archive *a, struct gn_letter *l, bool known, const uint8_t *text,
			bool (*installed)(void *ctx, const struct gn_app_name *app), void *ctx)
{
	struct gn_app_name app;
	uint8_t key[8] = {0};
	unsigned from = GN_BOX_PEOPLE, to = GN_BOXES;
	bool stranger, error = false;
	const uint8_t person = gn_archive_find(a, l->who);

	/* Whoever the user has written to is no stranger. */
	known = known || (person != GN_NO_BOX && person != GN_BOX_CALLS && !a->box[person].stranger);
	stranger = !known;
	l->state = GN_LETTER_RECEIVED;
	l->box = GN_NO_BOX;
	if (l->type == GN_BROADCAST) {
		memcpy(key, known ? calls : strange_calls, 8);
		from = known ? GN_BOX_CALLS : GN_BOX_STRANGE_CALLS;
		to = from + 1;
	} else if (l->type == GN_APP_DATA) {
		if (!gn_app_unwrap(&app, text, l->len) || !installed(ctx, &app)) {
			return true;
		}
		memcpy(key, app.c, 8);
		text += GN_APP_NAME_SIZE;
		l->len = (uint8_t)(l->len - GN_APP_NAME_SIZE);
		from = GN_BOX_APPS;
		to = GN_BOX_PEOPLE;
	} else if (l->type == GN_MSG) {
		memcpy(key, l->who.b, GN_ADDR_SIZE);
	} else {
		return true;
	}
	if (l->len > GN_LETTER_MAX) {
		return true; /* no packet can be that long */
	}
	/* It may have been a stranger's when it was stored, and no longer be one. */
	for (unsigned i = from; i < to; i++) {
		if (!memcmp(a->box[i].key, key, 8) && is_there(a, (uint8_t)i, l, &error)) {
			return true;
		}
	}
	if (l->type == GN_BROADCAST && is_there(a, known ? GN_BOX_STRANGE_CALLS : GN_BOX_CALLS, l, &error)) {
		return true;
	}
	if (error) {
		return false;
	}
	l->box = box_for(a, key, from, to, stranger);
	if (l->box == GN_NO_BOX) {
		return false;
	}
	if (l->type == GN_APP_DATA && a->box[l->box].unread == GN_PLACES) {
		l->box = GN_NO_BOX;
		return true;
	}
	return add(a, l->box, l, text);
}

/* -------------------------------- our own -------------------------------- */

bool gn_archive_compose(struct gn_archive *a, struct gn_addr to, bool is_signed, uint32_t time, const uint8_t *text,
			size_t len)
{
	struct gn_letter l = {0};
	uint8_t key[8] = {0}, box;
	bool broadcast;

	memcpy(key, to.b, GN_ADDR_SIZE);
	broadcast = !memcmp(key, calls, 8);
	if (len > (is_signed || broadcast ? (broadcast ? 134 : 150) : GN_LETTER_MAX) || a->unsent >= GN_MAX_UNSENT) {
		return false;
	}
	box = broadcast ? box_for(a, key, GN_BOX_CALLS, GN_BOX_CALLS + 1, false) :
			  box_for(a, key, GN_BOX_PEOPLE, GN_BOXES, false);
	if (box == GN_NO_BOX || a->box[box].pending >= 2 * GN_MAX_UNSENT) {
		return false;
	}
	l.who = to;
	l.time = time;
	l.type = broadcast ? GN_BROADCAST : GN_MSG;
	l.state = GN_LETTER_UNSENT;
	l.is_signed = is_signed;
	l.len = (uint8_t)len;
	return add(a, box, &l, text);
}

bool gn_archive_unsent(struct gn_archive *a, struct gn_letter *letter, uint8_t text[GN_LETTER_MAX])
{
	struct gn_letter l;

	letter->number = UINT32_MAX;
	for (uint8_t box = 0; a->unsent && box < GN_BOXES; box++) {
		struct gn_box *b = &a->box[box];
		unsigned seen = 0;

		for (unsigned i = 0; seen < b->pending && i < b->count; i++) {
			if (!look(a, box, (b->next + GN_PLACES - 1u - i) % GN_PLACES, &l, false)) {
				return false;
			}
			seen += is_pending(&l);
			if (l.state == GN_LETTER_UNSENT && l.number < letter->number) {
				*letter = l;
			}
		}
		b->pending = seen & 0x7Fu; /* fewer if a write that seemed to fail has not */
	}
	if (letter->number == UINT32_MAX) {
		a->unsent = 0; /* the same */
		return false;
	}
	if (!look(a, letter->box, letter->place, &l, true)) {
		return false;
	}
	memcpy(text, a->place + HEAD, l.len);
	return true;
}

bool gn_archive_update(struct gn_archive *a, const struct gn_letter *letter, enum gn_letter_state state, uint32_t seq)
{
	const struct where w = place_at(letter->box, letter->place);
	struct gn_letter l;
	struct gn_box b = a->box[letter->box];
	bool had_left;

	if (is_free(&b)) {
		return true;
	}
	if (!look(a, letter->box, letter->place, &l, false)) {
		return false;
	}
	if (l.number != letter->number || !is_pending(&l)) {
		return true;
	}
	had_left = l.state != GN_LETTER_UNSENT;
	l.state = (uint8_t)state;
	l.seq = seq;
	pack(&l, a->place);
	if (!a->fs.write(a->fs.ctx, w.path, w.at, a->place, HEAD)) {
		return false;
	}
	if (!had_left && a->unsent) {
		a->unsent--;
	}
	a->seq = seq > a->seq ? seq : a->seq;
	if (!is_pending(&l) && b.pending) {
		b.pending--;
		if (!store_entry(a, letter->box, &b)) {
			a->box[letter->box] = b; /* it is counted again after a reboot */
		}
	}
	return true;
}

bool gn_archive_settle(struct gn_archive *a, uint32_t seq, bool delivered)
{
	struct gn_letter l;

	for (uint8_t box = 0; box < GN_BOXES; box++) {
		struct gn_box *b = &a->box[box];
		unsigned seen = 0;

		for (unsigned i = 0; seen < b->pending && i < b->count; i++) {
			if (!look(a, box, (b->next + GN_PLACES - 1u - i) % GN_PLACES, &l, false)) {
				return false;
			}
			seen += is_pending(&l);
			if (l.state == GN_LETTER_SENT && l.seq == seq) {
				return gn_archive_update(a, &l, delivered ? GN_LETTER_DELIVERED : GN_LETTER_GIVEN_UP, seq);
			}
		}
		b->pending = seen & 0x7Fu;
	}
	return true;
}

/* ------------------------------- to look at ------------------------------- */

uint8_t gn_archive_box(const struct gn_archive *a, uint32_t before)
{
	uint8_t found = GN_NO_BOX;

	for (uint8_t i = 0; i < GN_BOXES; i++) {
		const struct gn_box *b = &a->box[i];

		if (!is_free(b) && b->count && b->last < before && (i < GN_BOX_APPS || i >= GN_BOX_PEOPLE) &&
		    (found == GN_NO_BOX || b->last > a->box[found].last)) {
			found = i;
		}
	}
	return found;
}

bool gn_archive_letter(struct gn_archive *a, uint8_t box, unsigned back, struct gn_letter *letter,
		       uint8_t text[GN_LETTER_MAX])
{
	if (box >= GN_BOXES || is_free(&a->box[box]) || back >= a->box[box].count ||
	    !look(a, box, (a->box[box].next + GN_PLACES - 1u - back) % GN_PLACES, letter, true) ||
	    letter->state == GN_LETTER_NONE) {
		return false;
	}
	memcpy(text, a->place + HEAD, letter->len);
	return true;
}

bool gn_archive_mark_read(struct gn_archive *a, uint8_t box)
{
	struct gn_box b = a->box[box];

	if (!b.unread) {
		return true;
	}
	b.unread = 0;
	return store_entry(a, box, &b);
}

bool gn_archive_delete(struct gn_archive *a, uint8_t box)
{
	struct gn_box b = {{0}, a->number, 0, 0, 0, 0, 0};
	bool ok = true;

	if (!store_entry(a, box, &b)) {
		return false;
	}
	for (unsigned place = 0; place < GN_PLACES; place += GN_PLACES_IN_PART) {
		const struct where w = place_at(box, place);

		ok = (a->fs.size(a->fs.ctx, w.path) == -1 || a->fs.remove(a->fs.ctx, w.path)) && ok;
	}
	a->unsent = 0;
	for (uint8_t i = 0; i < GN_BOXES; i++) {
		ok = recount(a, i) && ok;
	}
	return ok;
}

/* ------------------------------ applications ------------------------------ */

bool gn_archive_has(const struct gn_archive *a, const struct gn_app_name *app)
{
	for (unsigned i = GN_BOX_APPS; i < GN_BOX_PEOPLE; i++) {
		if (!memcmp(a->box[i].key, app->c, 8) && a->box[i].unread) {
			return true;
		}
	}
	return false;
}

bool gn_archive_take(struct gn_archive *a, const struct gn_app_name *app, struct gn_letter *letter,
		     uint8_t text[GN_LETTER_MAX])
{
	struct gn_letter l;
	struct gn_box b;

	letter->number = UINT32_MAX;
	for (uint8_t i = GN_BOX_APPS; i < GN_BOX_PEOPLE; i++) {
		b = a->box[i];
		if (!memcmp(b.key, app->c, 8) && b.unread &&
		    look(a, i, (b.next + GN_PLACES - (unsigned)b.unread) % GN_PLACES, &l, false) &&
		    l.number < letter->number) {
			*letter = l;
		}
	}
	if (letter->number == UINT32_MAX) {
		return false;
	}
	b = a->box[letter->box];
	if (!gn_archive_letter(a, letter->box, b.unread - 1u, letter, text)) {
		return false;
	}
	b.unread--;
	return store_entry(a, letter->box, &b);
}
