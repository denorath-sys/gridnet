/* SPDX-License-Identifier: GPL-3.0-only */
#include "contacts.h"
#include "text.h"

#include <string.h>

enum { RECORD = 32, NAME_AT = 5 }; /* address, length, name */

static const char path[] = "/lfs/contacts";

static bool same(struct gn_addr a, struct gn_addr b)
{
	return !memcmp(a.b, b.b, GN_ADDR_SIZE);
}

static bool is_free(const struct gn_contacts *c, unsigned place)
{
	return same(c->at[place].addr, (struct gn_addr){{0}});
}

static unsigned place_of(const struct gn_contacts *c, struct gn_addr addr)
{
	unsigned place = 0;

	while (place < GN_CONTACTS && !same(c->at[place].addr, addr)) {
		place++;
	}
	return place;
}

static size_t name_at(const struct gn_contacts *c, unsigned place, uint8_t name[GN_NAME_MAX])
{
	uint8_t r[RECORD];

	if (!c->fs.read(c->fs.ctx, path, place * RECORD, r, RECORD) || r[4] > GN_NAME_MAX) {
		return 0;
	}
	memcpy(name, r + NAME_AT, GN_NAME_MAX);
	return r[4];
}

/* As strcmp, by the order of letters. If `beginning`, 0 if a is the beginning of b. */
static int compare(const uint8_t *a, size_t a_len, const uint8_t *b, size_t b_len, bool beginning)
{
	const uint8_t *const a_end = a + a_len, *const b_end = b + b_len;

	while (a < a_end && b < b_end) {
		const int diff = gn_text_rank(gn_text_next(&a, a_end)) - gn_text_rank(gn_text_next(&b, b_end));

		if (diff) {
			return diff;
		}
	}
	return a < a_end ? 1 : b < b_end && !beginning ? -1 : 0;
}

static void take_in(struct gn_contacts *c, unsigned place, struct gn_addr addr, const uint8_t *name, size_t len)
{
	const uint8_t *p = name;

	c->at[place].addr = addr;
	for (int i = 0; i < 4; i++) {
		c->at[place].key[i] = p < name + len ? gn_text_rank(gn_text_next(&p, name + len)) : 0;
	}
}

static bool comes_before(const struct gn_contacts *c, unsigned a, unsigned b)
{
	uint8_t one[GN_NAME_MAX], two[GN_NAME_MAX];
	size_t len;
	const int diff = memcmp(c->at[a].key, c->at[b].key, sizeof(c->at[a].key));

	if (diff) {
		return diff < 0;
	}
	len = name_at(c, a, one);
	return compare(one, len, two, name_at(c, b, two), false) < 0;
}

static void sort(struct gn_contacts *c)
{
	c->count = 0;
	for (unsigned place = 0; place < GN_CONTACTS; place++) {
		unsigned to = c->count;

		if (is_free(c, place)) {
			continue;
		}
		for (; to > 0 && comes_before(c, place, c->order[to - 1]); to--) {
			c->order[to] = c->order[to - 1];
		}
		c->order[to] = (uint8_t)place;
		c->count++;
	}
}

bool gn_contacts_load(struct gn_contacts *c, const struct gn_fs *fs)
{
	int32_t size;

	memset(c, 0, sizeof(*c));
	c->fs = *fs;
	size = fs->size(fs->ctx, path);
	if (size == -2) {
		return false;
	}
	for (unsigned place = 0; place < GN_CONTACTS && (int32_t)((place + 1) * RECORD) <= size; place++) {
		uint8_t r[RECORD];
		struct gn_addr addr;

		if (!fs->read(fs->ctx, path, place * RECORD, r, RECORD)) {
			return false;
		}
		memcpy(addr.b, r, GN_ADDR_SIZE);
		take_in(c, place, addr, r + NAME_AT, r[4] <= GN_NAME_MAX ? r[4] : 0);
	}
	sort(c);
	return true;
}

size_t gn_contacts_name(const struct gn_contacts *c, struct gn_addr addr, uint8_t name[GN_NAME_MAX])
{
	const unsigned place = same(addr, (struct gn_addr){{0}}) ? GN_CONTACTS : place_of(c, addr);

	return place == GN_CONTACTS ? 0 : name_at(c, place, name);
}

struct gn_addr gn_contacts_get(const struct gn_contacts *c, unsigned index)
{
	return index < c->count ? c->at[c->order[index]].addr : (struct gn_addr){{0}};
}

unsigned gn_contacts_find(const struct gn_contacts *c, const uint8_t *text, size_t len)
{
	uint8_t name[GN_NAME_MAX];
	unsigned i = 0;

	for (; i < c->count; i++) {
		const size_t name_len = name_at(c, c->order[i], name);

		if (len && !compare(text, len, name, name_len, true)) {
			return i;
		}
	}
	return i;
}

static bool store(struct gn_contacts *c, unsigned place, struct gn_addr addr, const uint8_t *name, size_t len)
{
	uint8_t r[RECORD] = {0};

	memcpy(r, addr.b, GN_ADDR_SIZE);
	r[4] = (uint8_t)len;
	memcpy(r + NAME_AT, name, len);
	if (!c->fs.write(c->fs.ctx, path, place * RECORD, r, RECORD)) {
		return false;
	}
	take_in(c, place, addr, name, len);
	sort(c);
	return true;
}

bool gn_contacts_set(struct gn_contacts *c, struct gn_addr addr, const uint8_t *name, size_t len)
{
	unsigned place = place_of(c, addr);

	if (same(addr, (struct gn_addr){{0}}) || !len || len > GN_NAME_MAX) {
		return false;
	}
	if (place == GN_CONTACTS) {
		place = place_of(c, (struct gn_addr){{0}}); /* the first free one, so the file has no holes */
	}
	return place < GN_CONTACTS && store(c, place, addr, name, len);
}

bool gn_contacts_remove(struct gn_contacts *c, struct gn_addr addr)
{
	const unsigned place = same(addr, (struct gn_addr){{0}}) ? GN_CONTACTS : place_of(c, addr);

	return place == GN_CONTACTS || store(c, place, (struct gn_addr){{0}}, (const uint8_t *)"", 0);
}
