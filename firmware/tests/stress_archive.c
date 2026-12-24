/* SPDX-License-Identifier: GPL-3.0-only */
/* The archive against a simple model of it, while the power fails during any
 * change. After each reboot it has to say the same as the model, before or after
 * what was going on. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>

#include "archive.h"
#ifdef ON_LITTLEFS
#include "littlefs/flash.h"
#define ROUNDS 4000
#define SOON 12
#else
#include "disk.h"
#ifndef ROUNDS /* fewer for the emulator */
#define ROUNDS 12000
#endif
#define SOON 5
#endif

#define PEOPLE 100

struct note {
	uint32_t what, seq;
	uint8_t state;
	bool own;
};

struct model {
	unsigned count, unread;
	bool known;
	struct note note[GN_PLACES]; /* oldest first */
};

static uint32_t state = 1;
static struct gn_archive archive;
static struct model model[PEOPLE], before;
static uint32_t what, next_id, next_seq;
static const struct gn_app_name shop = {"SHOP"};

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

static struct gn_addr address(unsigned i)
{
	return (struct gn_addr){{1, 2, (uint8_t)(i / 50), (uint8_t)(1 + i % 50)}};
}

static bool installed(void *ctx, const struct gn_app_name *app)
{
	(void)ctx;
	return !memcmp(app->c, shop.c, 8);
}

#ifdef ON_LITTLEFS
static void boot(void)
{
	flash_mount();
	assert(gn_archive_load(&archive, &flash_fs));
}

static void new_disk(void)
{
	flash_clear();
	assert(gn_archive_load(&archive, &flash_fs));
}
#else
static struct disk disk;
#define cut disk.cut

static void boot(void)
{
	const struct gn_fs fs = disk_fs(&disk);

	assert(gn_archive_load(&archive, &fs));
}

static void new_disk(void)
{
	disk_clear(&disk);
	boot();
}
#endif

/* Newest at the end; the oldest goes, but not one that has not left yet. */
static void add(struct model *m, struct note n)
{
	unsigned at = 0;

	if (m->count == GN_PLACES) {
		while (m->note[at].state == GN_LETTER_UNSENT) {
			at++;
		}
		/* The ring goes on behind those it has skipped: they are now the newest but one. */
		if (at) {
			struct note kept[GN_PLACES];

			memcpy(kept, m->note, at * sizeof(kept[0]));
			memmove(m->note, m->note + at + 1, (GN_PLACES - at - 1) * sizeof(kept[0]));
			memcpy(m->note + GN_PLACES - at - 1, kept, at * sizeof(kept[0]));
		} else {
			memmove(m->note, m->note + 1, (GN_PLACES - 1) * sizeof(m->note[0]));
		}
		m->count--;
	}
	m->unread = n.own ? 0 : m->unread + at + 1 > GN_PLACES ? GN_PLACES : m->unread + at + 1;
	m->note[m->count++] = n;
}

static bool same(unsigned who, const struct model *m)
{
	const uint8_t box = gn_archive_find(&archive, address(who));
	struct gn_letter l;
	uint8_t text[GN_LETTER_MAX];
	uint32_t w;

	if (box == GN_NO_BOX || !archive.box[box].count) {
		return !m->count;
	}
	if (archive.box[box].count != m->count || archive.box[box].unread != m->unread) {
		return false;
	}
	for (unsigned i = 0; i < m->count; i++) {
		const struct note *n = &m->note[m->count - 1 - i];

		assert(gn_archive_letter(&archive, box, i, &l, text));
		memcpy(&w, text, 4);
		if (w != n->what || l.state != n->state || (n->seq && l.seq != n->seq)) {
			return false;
		}
		assert(!memcmp(l.who.b, address(who).b, 4) && l.len == 4 + w % 200 && (l.len == 4 || text[l.len - 1] == (uint8_t)w));
	}
	return true;
}

static void compare_all(unsigned people)
{
	unsigned unsent = 0, pending = 0, counted = 0;

	for (unsigned i = 0; i < people; i++) {
		assert(same(i, &model[i]));
		for (unsigned k = 0; k < model[i].count; k++) {
			unsent += model[i].note[k].state == GN_LETTER_UNSENT;
			pending += model[i].note[k].state == GN_LETTER_UNSENT || model[i].note[k].state == GN_LETTER_SENT;
		}
	}
	for (unsigned i = 0; i < GN_BOXES; i++) {
		counted += archive.box[i].pending;
	}
	assert(archive.unsent == unsent && counted == pending);
	assert(archive.seq == next_seq);
}

static uint8_t *text_for(uint32_t w)
{
	static uint8_t text[GN_LETTER_MAX];

	memset(text, (int)(uint8_t)w, sizeof(text));
	memcpy(text, &w, 4);
	return text;
}

static bool receive(unsigned who, bool known, uint32_t id, uint32_t w)
{
	struct gn_letter l = {.who = address(who), .id = id, .seq = id * 7, .type = GN_MSG, .len = (uint8_t)(4 + w % 200)};

	return gn_archive_receive(&archive, &l, known, text_for(w), installed, NULL);
}

/* Few people, so that nobody has to go. */
static unsigned few(unsigned rounds)
{
	const unsigned people = 5;
	unsigned cuts = 0;

	for (unsigned round = 0; round < rounds; round++) {
		const unsigned who = rnd(3) ? 0 : rnd(people), kind = rnd(16);
		struct model *m = &model[who], *changed = m;
		struct gn_letter l;
		uint8_t text[GN_LETTER_MAX];
		bool ok = true, offered = false, sent = false;

		cut = rnd(8) ? -1 : (long)(1 + rnd(SOON));
		before = *m;
		if (kind < 7) {
			add(m, (struct note){++what, 0, GN_LETTER_RECEIVED, false});
			ok = receive(who, true, ++next_id, what);
			offered = true;
		} else if (kind < 10) {
			const bool room = archive.unsent < GN_MAX_UNSENT && archive.box[gn_archive_find(&archive, address(who)) == GN_NO_BOX ? 0 : gn_archive_find(&archive, address(who))].pending < 2 * GN_MAX_UNSENT;

			++what;
			ok = gn_archive_compose(&archive, address(who), false, 0, text_for(what), 4 + what % 200);
			assert(ok ? room : !room || !cut);
			if (room) {
				add(m, (struct note){what, 0, GN_LETTER_UNSENT, true});
			}
			ok = ok || !room;
		} else if (kind < 12 && archive.unsent) {
			unsigned i = 0;

			assert(gn_archive_unsent(&archive, &l, text));
			changed = NULL;
			for (unsigned p = 0; p < people; p++) {
				if (!memcmp(address(p).b, l.who.b, 4)) {
					changed = &model[p];
				}
			}
			before = *changed;
			while (memcmp(&changed->note[i].what, text, 4)) {
				i++;
			}
			for (unsigned p = 0; p < people; p++) { /* it was the oldest */
				for (unsigned k = 0; k < model[p].count; k++) {
					assert(model[p].note[k].state != GN_LETTER_UNSENT || model[p].note[k].what >= changed->note[i].what);
				}
			}
			changed->note[i].state = GN_LETTER_SENT;
			changed->note[i].seq = ++next_seq;
			sent = true;
			ok = gn_archive_update(&archive, &l, GN_LETTER_SENT, next_seq);
		} else if (kind < 14) {
			for (unsigned k = 0; k < m->count; k++) {
				if (m->note[k].state == GN_LETTER_SENT) {
					m->note[k].state = round & 1 ? GN_LETTER_DELIVERED : GN_LETTER_GIVEN_UP;
					ok = gn_archive_settle(&archive, m->note[k].seq, round & 1);
					break;
				}
			}
		} else if (kind == 14 && gn_archive_find(&archive, address(who)) != GN_NO_BOX) {
			m->unread = 0;
			ok = gn_archive_mark_read(&archive, gn_archive_find(&archive, address(who)));
		} else if (rnd(100) == 0 && gn_archive_find(&archive, address(who)) != GN_NO_BOX) {
			memset(m, 0, sizeof(*m));
			ok = gn_archive_delete(&archive, gn_archive_find(&archive, address(who)));
		}
		if (!cut) {
			const unsigned person = (unsigned)(changed - model);

			cuts++;
			cut = -1;
			boot();
			if (offered) { /* the ESP32-C3 offers it again, if it was not told */
				assert(receive(person, true, next_id, what));
			} else if (!same(person, changed)) {
				assert(!ok);
				*changed = before;
				next_seq -= sent;
			}
			compare_all(people);
		} else {
			assert(ok);
		}
		cut = -1;
		if (round % 16 == 0) {
			compare_all(people);
		}
		if (round % 200 == 0) {
			boot();
			compare_all(people);
		}
	}
	return cuts;
}

/* Strangers and acquaintances, more than there is room for. */
static void many(void)
{
	unsigned known = 0, strangers = 0, all = 0;
	uint32_t last = UINT32_MAX;

	assert(gn_archive_compose(&archive, address(0), false, 0, text_for(400), 4 + 400 % 200));
	for (unsigned i = 1; i < 60; i++) {
		assert(receive(i, true, ++next_id, i));
	}
	for (unsigned round = 0; round < 3000; round++) {
		assert(receive(60 + rnd(40), false, ++next_id, round));
	}
	for (unsigned i = 0; i < 60; i++) { /* they have not pushed out anybody */
		known += gn_archive_find(&archive, address(i)) != GN_NO_BOX;
	}
	assert(known == 60);
	assert(gn_archive_find(&archive, address(0)) != GN_NO_BOX); /* has not left yet */
	for (uint8_t b = gn_archive_box(&archive, UINT32_MAX); b != GN_NO_BOX; b = gn_archive_box(&archive, last)) {
		assert(archive.box[b].last < last);
		last = archive.box[b].last;
		strangers += archive.box[b].stranger;
		all++;
	}
	assert(strangers == 20 && all == GN_BOXES - GN_BOX_PEOPLE);
	new_disk(); /* the other way round */
	for (unsigned i = 0; i < 40; i++) {
		assert(receive(i, false, ++next_id, i));
	}
	for (unsigned i = 40; i < 100; i++) {
		assert(receive(i, true, ++next_id, i));
	}
	for (unsigned i = known = strangers = 0; i < 100; i++) {
		*(i < 40 ? &strangers : &known) += gn_archive_find(&archive, address(i)) != GN_NO_BOX;
	}
	assert(known == 60 && strangers == 20);
	for (unsigned i = 0; i < 40; i++) {
		assert(receive(i, false, ++next_id, i));
	}
	/* Whoever we write to is no stranger. */
	for (unsigned i = 60; i < 100; i++) {
		uint8_t box = gn_archive_find(&archive, address(i));

		if (box != GN_NO_BOX) {
			assert(gn_archive_compose(&archive, address(i), false, 0, text_for(1), 5));
			assert(!archive.box[box].stranger && receive(i, false, ++next_id, 1) && !archive.box[box].stranger);
			break;
		}
	}
	boot();
}

static bool for_app(const char *name, unsigned who, bool known, uint32_t id, const char *text)
{
	uint8_t payload[GN_LETTER_MAX] = {0};
	struct gn_letter l = {.who = address(who), .id = id, .seq = id, .type = GN_APP_DATA};

	memcpy(payload, name, strlen(name));
	memcpy(payload + 8, text, strlen(text));
	l.len = (uint8_t)(8 + strlen(text));
	return gn_archive_receive(&archive, &l, known, payload, installed, NULL);
}

static void applications(void)
{
	const struct gn_app_name chess = {"CHESS"};
	struct gn_letter l;
	uint8_t text[GN_LETTER_MAX];

	assert(!gn_archive_has(&archive, &shop) && !gn_archive_take(&archive, &shop, &l, text));
	assert(for_app("SHOP", 1, true, 1, "first") && for_app("SHOP", 2, false, 2, "second"));
	assert(for_app("SHOP", 2, false, 2, "second"));		       /* once more */
	assert(for_app("SHOP", 2, true, 2, "second"));		       /* and no longer a stranger */
	assert(for_app("SHOP", 1, true, 3, "third"));
	assert(for_app("CHESS", 1, true, 4, "e4") && for_app("shop", 1, true, 5, "?") && for_app("", 1, true, 6, "?"));
	assert(!gn_archive_has(&archive, &chess) && gn_archive_has(&archive, &shop));
	boot();
	for (int i = 0; i < 3; i++) {
		static const char *const expected[] = {"first", "second", "third"};

		assert(gn_archive_take(&archive, &shop, &l, text));
		assert(l.len == strlen(expected[i]) && !memcmp(text, expected[i], l.len) && l.who.b[3] == (i == 1 ? 3 : 2));
	}
	assert(!gn_archive_has(&archive, &shop));
	assert(for_app("SHOP", 1, true, 3, "third") && !gn_archive_has(&archive, &shop)); /* taken, and offered again */
	/* A stranger without end takes nobody's place, and the oldest stay. */
	for (uint32_t i = 0; i < 400; i++) {
		char order[8] = {(char)('a' + i / 100), (char)('0' + i / 10 % 10), (char)('0' + i % 10)};

		assert(for_app("SHOP", 3, false, 100 + i, order));
	}
	assert(for_app("SHOP", 1, true, 600, "friend"));
	for (unsigned i = 0; i < GN_PLACES; i++) {
		assert(gn_archive_take(&archive, &shop, &l, text) && l.id == 100 + i);
	}
	assert(gn_archive_take(&archive, &shop, &l, text) && l.id == 600);
	assert(!gn_archive_take(&archive, &shop, &l, text));
}

static void broadcasts(void)
{
	const struct gn_addr all = {{255, 255, 255, 255}};
	struct gn_letter l = {.who = address(1), .id = 9, .seq = 9, .type = GN_BROADCAST, .len = 2};
	uint8_t text[GN_LETTER_MAX];

	assert(gn_archive_receive(&archive, &l, true, (const uint8_t *)"hi", installed, NULL) && l.box == GN_BOX_CALLS);
	assert(gn_archive_receive(&archive, &l, false, (const uint8_t *)"hi", installed, NULL) && l.box == GN_NO_BOX);
	l.id = 10;
	assert(gn_archive_receive(&archive, &l, false, (const uint8_t *)"hi", installed, NULL) && l.box == GN_BOX_STRANGE_CALLS);
	assert(!gn_archive_compose(&archive, all, false, 0, text_for(1), 135));
	assert(gn_archive_compose(&archive, all, false, 0, text_for(1), 134));
	assert(gn_archive_unsent(&archive, &l, text) && l.type == GN_BROADCAST && l.box == GN_BOX_CALLS && l.len == 134);
	assert(gn_archive_find(&archive, all) == GN_BOX_CALLS && archive.box[GN_BOX_CALLS].count == 2);
}

#ifndef ON_LITTLEFS
/* Whatever is in the files, nothing outside of the memory is touched. */
static void garbage(void)
{
	for (unsigned round = 0; round < ROUNDS / 40; round++) {
		struct gn_letter l;
		uint8_t text[GN_LETTER_MAX];

		for (unsigned i = 0; i < DISK_FILES; i++) {
			for (unsigned k = 0; disk.file[i].data && disk.file[i].size && k < 40; k++) {
				disk.file[i].data[rnd((uint32_t)disk.file[i].size)] = (uint8_t)rnd(256);
			}
		}
		{
			const struct gn_fs fs = disk_fs(&disk);

			if (!gn_archive_load(&archive, &fs)) {
				continue;
			}
		}
		for (unsigned i = 0; i < 30; i++) {
			receive(rnd(PEOPLE), rnd(2), rnd(9), i);
			for_app("SHOP", rnd(5), rnd(2), rnd(9), "x");
			gn_archive_letter(&archive, (uint8_t)rnd(256), rnd(200), &l, text);
			gn_archive_take(&archive, &shop, &l, text);
			gn_archive_compose(&archive, address(rnd(PEOPLE)), rnd(2), 0, text_for(i), rnd(150));
			if (gn_archive_unsent(&archive, &l, text)) {
				gn_archive_update(&archive, &l, GN_LETTER_SENT, rnd(100));
			}
			gn_archive_settle(&archive, rnd(100), rnd(2));
		}
	}
}

#else
/* With every box in use and full. */
static void costs(void)
{
	struct gn_letter l;
	uint8_t text[GN_LETTER_MAX];
	unsigned long blocks;

	new_disk();
	for (unsigned i = 0; i < 76 * GN_PLACES; i++) {
		assert(receive(i % 76, i % 76 > 23, ++next_id, 200 + i % 9));
	}
	blocks = (unsigned long)lfs_fs_size(&lfs);
	erased = programmed = bytes_read = 0;
	for (unsigned i = 0; i < 300; i++) {
		assert(receive(rnd(76), true, ++next_id, i));
	}
	cost("store a letter", 300);
	for (unsigned i = 0; i < 300; i++) {
		assert(gn_archive_letter(&archive, (uint8_t)(GN_BOX_PEOPLE + rnd(76)), rnd(GN_PLACES), &l, text));
	}
	cost("read a letter", 300);
	for (unsigned i = 0; i < 100; i++) {
		assert(gn_archive_compose(&archive, address(rnd(76)), false, 0, text_for(i), 100));
		assert(gn_archive_unsent(&archive, &l, text) && gn_archive_update(&archive, &l, GN_LETTER_SENT, ++next_seq));
		assert(gn_archive_settle(&archive, next_seq, true));
	}
	cost("write one until it is delivered", 100);
	assert(gn_archive_load(&archive, &flash_fs));
	cost("start", 1);
	assert(gn_archive_delete(&archive, GN_BOX_PEOPLE));
	cost("delete a box", 1);
	printf("%lu KB for 76 full boxes\n", blocks * 4);
}
#endif

int main(int argc, char **argv)
{
	unsigned cuts;

#ifdef __riscv
	(void)argc, (void)argv;
#else
	state = argc > 1 ? (uint32_t)atoi(argv[1]) : 1;
#endif
	new_disk();
	cuts = few(ROUNDS);
	assert(cuts > ROUNDS / 30);
	new_disk();
	applications();
	broadcasts();
	new_disk();
	many();
#ifdef ON_LITTLEFS
	costs();
#else
	garbage();
	disk_clear(&disk);
#endif
	printf("stress_archive: ok, %u power cuts\n", cuts);
	return 0;
}
