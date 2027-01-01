/* SPDX-License-Identifier: GPL-3.0-only */
/* Power cuts in the middle of everything the storage does, on a flash that
 * behaves like one: programming only clears bits, erasing sets a whole sector,
 * and either can stop half way and leave a mess. After each cut, what is there
 * must be what was there before the operation, or what it was to be after. */
#undef NDEBUG
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "storage.h"

#define SECTORS_MAX 36
#define MESSAGES_MAX GN_MAX_OUTBOX

static uint32_t state = 1;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

/* ---------------------------------- flash --------------------------------- */

static uint8_t chip[SECTORS_MAX][GN_SECTOR_SIZE];
static bool broken[SECTORS_MAX];
static uint32_t erased[SECTORS_MAX];
static uint32_t sectors;
static uint32_t cut_in; /* writes and erasures until the power fails; 0: never */
static unsigned long long programmed;
static jmp_buf power;

static bool on_read(void *ctx, uint32_t addr, void *data, size_t len)
{
	(void)ctx;
	assert(addr + len <= sectors * GN_SECTOR_SIZE);
	memcpy(data, &chip[0][0] + addr, len);
	return true;
}

static bool on_erase(void *ctx, uint32_t sector)
{
	(void)ctx;
	assert(sector < sectors);
	erased[sector]++;
	if (cut_in && --cut_in == 0) {
		const uint32_t how = rnd(5), until = rnd(GN_SECTOR_SIZE);

		if (how == 4) { /* just begun, at the header */
			chip[sector][4 + rnd(12)] |= (uint8_t)rnd(256);
		}

		for (uint32_t i = 0; i < GN_SECTOR_SIZE; i++) {
			if (how == 0 || (how == 1 && i < until) || (how == 2 && i >= until)) {
				chip[sector][i] |= (uint8_t)(rnd(3) ? 0xFF : rnd(256));
			}
		}
		longjmp(power, 1);
	}
	if (broken[sector] && rnd(2)) {
		return false;
	}
	memset(chip[sector], 0xFF, GN_SECTOR_SIZE);
	return true;
}

static bool on_program(void *ctx, uint32_t addr, const void *data, size_t len)
{
	uint8_t *to = &chip[0][0] + addr;
	const uint8_t *from = data;

	(void)ctx;
	assert(len && addr % GN_WRITE_ALIGN == 0 && len % GN_WRITE_ALIGN == 0);
	assert(addr / GN_SECTOR_SIZE == (addr + len - 1) / GN_SECTOR_SIZE && addr + len <= sectors * GN_SECTOR_SIZE);
	for (size_t i = 0; i < len; i++) {
		assert(to[i] == 0xFF);
	}
	programmed += len;
	if (cut_in && --cut_in == 0) {
		const uint32_t how = rnd(3);
		const size_t until = rnd((uint32_t)len + 1);

		for (size_t i = 0; i < len; i++) {
			if (how == 0 ? i < until : how == 1 ? i >= until : rnd(2)) {
				to[i] = from[i];
			} else if (i == until) {
				to[i] = (uint8_t)(from[i] | rnd(256));
			}
		}
		longjmp(power, 1);
	}
	memcpy(to, from, len);
	if (broken[addr / GN_SECTOR_SIZE] && rnd(3)) {
		to[rnd((uint32_t)len)] ^= 0x10;
	}
	return true;
}

/* ------------------------- what ought to be stored ------------------------ */

struct model {
	bool has_identity, introduced;
	struct gn_addr address;
	uint8_t seed[GN_SEED_SIZE];
	size_t links;
	struct gn_pairing_link link[GN_MAX_LINKS]; /* zero beyond `links`; it has no padding */
	uint32_t seq;
	uint8_t week;
	struct gn_peer_record peer[GN_MAX_PEERS];
	bool used[GN_MAX_PEERS];
	uint32_t numbers;
	struct {
		uint32_t slot, seq;
	} number[GN_MAX_DELIVERED_NUMBERS];
	struct {
		struct gn_message msg;
		bool used;
		uint8_t text[GN_PAYLOAD_MAX];
	} message[MESSAGES_MAX];
	uint32_t hours, last_id;
	struct {
		struct gn_kept_message msg; /* id 0: free */
		uint8_t text[GN_PAYLOAD_MAX];
	} kept[GN_MAX_KEPT]; /* by id */
};

static struct model before, after, found;
static struct gn_storage running;
static struct gn_auth auth;
static struct gn_node node;

static int by_slot_and_seq(const void *a, const void *b)
{
	return memcmp(a, b, sizeof(before.number[0]));
}

static bool equal(const struct model *a, const struct model *b)
{
	if (a->has_identity != b->has_identity || memcmp(&a->address, &b->address, 4) != 0 ||
	    memcmp(a->seed, b->seed, GN_SEED_SIZE) != 0 || a->links != b->links ||
	    memcmp(a->link, b->link, sizeof(a->link)) != 0 || a->seq != b->seq || a->introduced != b->introduced ||
	    a->week != b->week || a->numbers != b->numbers ||
	    memcmp(a->number, b->number, a->numbers * sizeof(a->number[0])) != 0) {
		return false;
	}
	for (size_t i = 0; i < GN_MAX_PEERS; i++) {
		const struct gn_peer_record *p = &a->peer[i], *q = &b->peer[i];

		if (a->used[i] != b->used[i] ||
		    (a->used[i] && (memcmp(p->addr.b, q->addr.b, 4) != 0 || memcmp(p->key, q->key, GN_KEY_SIZE) != 0 ||
				    p->highest != q->highest || p->floor != q->floor || p->mark != q->mark ||
				    p->hours != q->hours || p->seen != q->seen))) {
			return false;
		}
	}
	for (size_t i = 0; i < MESSAGES_MAX; i++) {
		const struct gn_message *m = &a->message[i].msg, *o = &b->message[i].msg;

		if (a->message[i].used != b->message[i].used ||
		    (a->message[i].used &&
		     (m->seq != o->seq || m->age != o->age || m->type != o->type || m->len != o->len ||
		      m->is_signed != o->is_signed || memcmp(m->dst.b, o->dst.b, 4) != 0 ||
		      memcmp(a->message[i].text, b->message[i].text, m->len) != 0))) {
			return false;
		}
	}
	if (a->hours != b->hours || a->last_id != b->last_id) {
		return false;
	}
	for (size_t i = 0; i < GN_MAX_KEPT; i++) {
		const struct gn_kept_message *m = &a->kept[i].msg, *o = &b->kept[i].msg;

		if (m->id != o->id || (m->id && (m->hour != o->hour || memcmp(m->src.b, o->src.b, 4) != 0 ||
						 m->seq != o->seq || m->type != o->type || m->len != o->len ||
						 m->trust != o->trust || m->known != o->known ||
						 memcmp(a->kept[i].text, b->kept[i].text, m->len) != 0))) {
			return false;
		}
	}
	return true;
}

static int by_id(const void *a, const void *b)
{
	const uint32_t x = ((const struct gn_kept_message *)a)->id, y = ((const struct gn_kept_message *)b)->id;

	return (x > y) - (x < y);
}

static void sort(struct model *m)
{
	qsort(m->kept, GN_MAX_KEPT, sizeof(m->kept[0]), by_id);
	qsort(m->number, m->numbers, sizeof(m->number[0]), by_slot_and_seq);
}

static uint32_t on_random(void *ctx, uint32_t max)
{
	(void)ctx;
	return max / 2;
}

/* What would a device find that is switched on now? The one that is running goes
 * on, unless `restart`: what it has in memory must stay right for long. */
static void read_back(bool restart)
{
	static struct gn_storage other;
	struct gn_storage *s = restart ? &running : &other;
	const struct gn_flash flash = {NULL, sectors, on_read, on_erase, on_program};
	struct gn_node_config cfg;

	memset(&found, 0, sizeof(found));
	memset(&auth, 0, sizeof(auth));
	memset(&cfg, 0, sizeof(cfg));
	assert(gn_storage_mount(s, &flash));
	found.has_identity = gn_storage_identity(s, &found.address, found.seed);
	memset(found.link, 0, sizeof(found.link));
	found.links = gn_storage_links(s, found.link);
	gn_storage_load_auth(s, &auth);
	gn_storage_load_config(s, &cfg);
	found.seq = cfg.seq;
	found.introduced = cfg.introduced;
	found.week = auth.week_hours;
	for (size_t i = 0; i < GN_MAX_PEERS; i++) {
		found.used[i] = auth.peer[i].flags & 1;
		found.peer[i] = auth.peer[i].rec;
	}
	for (size_t i = 0; i < auth.numbers; i++) {
		found.number[i].slot = auth.number_of[i];
		found.number[i].seq = auth.number[i];
	}
	found.numbers = auth.numbers;
	sort(&found);
	memset(&node, 0, sizeof(node));
	node.cfg.cb.random = on_random;
	gn_storage_resume(s, &node, 0);
	for (size_t i = 0; i < node.outbox_count; i++) {
		const struct gn_outgoing *m = &node.outbox[i];
		size_t at = 0;

		assert(i == 0 || m->seq > node.outbox[i - 1].seq);
		while (at < MESSAGES_MAX && !(before.message[at].used && before.message[at].msg.seq == m->seq) &&
		       !(after.message[at].used && after.message[at].msg.seq == m->seq)) {
			at++;
		}
		assert(at < MESSAGES_MAX && !found.message[at].used);
		found.message[at].used = true;
		found.message[at].msg.dst = m->dst;
		found.message[at].msg.seq = m->seq;
		found.message[at].msg.age = (uint32_t)(-m->added_at / 1000) - 1800; /* for the restart */
		found.message[at].msg.type = m->type;
		found.message[at].msg.len = m->len;
		found.message[at].msg.is_signed = m->is_signed;
		assert(gn_storage_load(s, m->seq, found.message[at].text));
	}
	found.hours = s->hours;
	found.last_id = s->last_id;
	for (size_t i = 0; i < GN_MAX_KEPT; i++) {
		if (s->kept[i].id) {
			assert(gn_storage_kept(s, s->kept[i].id, &found.kept[i].msg, found.kept[i].text));
		}
	}
	sort(&found);
}

/* ------------------------------- operations ------------------------------- */

static uint32_t next_message = 1;

static void remove_numbers(uint32_t slot, uint32_t keep_one_in)
{
	uint32_t kept = 0;

	for (uint32_t i = 0; i < after.numbers; i++) {
		if (after.number[i].slot != slot || (keep_one_in && rnd(keep_one_in) == 0)) {
			after.number[kept++] = after.number[i];
		}
	}
	after.numbers = kept;
}

static void add_number(uint32_t slot, uint32_t seq)
{
	for (uint32_t i = 0; i < after.numbers; i++) {
		if (after.number[i].slot == slot && after.number[i].seq == seq) {
			return;
		}
	}
	after.number[after.numbers].slot = slot;
	after.number[after.numbers++].seq = seq;
}

static void show_auth(void)
{
	auth.numbers = (uint16_t)after.numbers;
	for (uint32_t i = 0; i < after.numbers; i++) {
		auth.number[i] = after.number[i].seq;
		auth.number_of[i] = (uint8_t)after.number[i].slot;
	}
}

static void keep(size_t at, uint32_t length)
{
	struct gn_kept_message *m = &after.kept[at].msg;

	m->hour = after.hours;
	m->src = (struct gn_addr){{9, 8, 7, (uint8_t)rnd(256)}};
	m->seq = rnd(1000000);
	m->type = rnd(2) ? GN_MSG : GN_BROADCAST;
	m->len = (uint8_t)length;
	m->trust = (enum gn_trust)(1 + rnd(4));
	m->known = rnd(2);
	for (size_t i = 0; i < length; i++) {
		after.kept[at].text[i] = (uint8_t)rnd(256);
	}
	after.last_id++;
	assert(gn_storage_keep(&running, m, after.kept[at].text));
	assert(m->id == after.last_id && m->hour == after.hours);
}

static void operate_kept(uint32_t messages, uint32_t length)
{
	/* The free ones come first. */
	const size_t at = GN_MAX_KEPT - 1 - rnd(messages);
	const uint32_t id = after.kept[at].msg.id;

	if (id && rnd(3) == 0) {
		memset(&after.kept[at], 0, sizeof(after.kept[at]));
		assert(gn_storage_drop(&running, id));
		assert(!gn_storage_drop(&running, id));
	} else if (!after.kept[GN_MAX_KEPT - messages].msg.id) {
		keep(0, rnd(3) ? length : rnd(length + 1));
	}
}

static void operate(uint32_t peers, uint32_t messages, uint32_t numbers, uint32_t length)
{
	const uint32_t slot = rnd(peers), at = rnd(messages);
	uint32_t what = rnd(125);

	if (what >= 100) {
		operate_kept(4 * messages, length);
	} else if (what < 30) {
		struct gn_peer_record *p = &after.peer[slot];

		if (!after.used[slot] || rnd(10) == 0) {
			memset(p, 0, sizeof(*p));
			remove_numbers(slot, 0);
			for (size_t i = 0; i < GN_KEY_SIZE; i++) {
				p->key[i] = (uint8_t)rnd(256);
			}
			p->addr = (struct gn_addr){{1, 2, (uint8_t)rnd(256), (uint8_t)slot}};
		}
		after.used[slot] = true;
		p->highest += rnd(1000);
		p->floor = rnd(10);
		p->mark = rnd(1000);
		p->hours = (uint8_t)rnd(25);
		p->seen = true;
		if (rnd(3) == 0) {
			remove_numbers(slot, 2);
		}
		for (uint32_t i = rnd(4) ? rnd(3) : rnd(200); i > 0 && after.numbers < numbers; i--) {
			add_number(slot, 10 + rnd(100000));
		}
		show_auth();
		gn_storage_store_peer(&running, (uint8_t)slot, p);
	} else if (what < 60) {
		if (after.used[slot] && after.numbers < numbers) {
			const uint32_t seq = 10 + rnd(100000);

			add_number(slot, seq);
			show_auth();
			gn_storage_store_delivered(&running, (uint8_t)slot, seq);
		}
	} else if (what < 65) {
		after.seq += 1 + rnd(1000);
		assert(gn_storage_store_seq(&running, after.seq));
	} else if (what < 70) {
		after.week = (uint8_t)rnd(168);
		after.hours++;
		gn_storage_store_week(&running, after.week);
	} else if (what < 71) {
		after.introduced = true;
		gn_storage_store_introduced(&running);
	} else if (what < 72) {
		after.has_identity = true;
		after.address.b[3] = (uint8_t)rnd(256);
		after.seed[rnd(GN_SEED_SIZE)] = (uint8_t)rnd(256);
		assert(gn_storage_set_identity(&running, after.address, after.seed));
	} else if (what < 73) {
		memset(after.link, 0, sizeof(after.link));
		after.links = rnd(GN_MAX_LINKS + 1);
		for (size_t i = 0; i < after.links * sizeof(after.link[0]); i++) {
			((uint8_t *)after.link)[i] = (uint8_t)rnd(256);
		}
		assert(gn_storage_set_links(&running, after.link, after.links));
	} else if (!after.message[at].used) {
		struct gn_message *m = &after.message[at].msg;

		after.message[at].used = true;
		m->dst = (struct gn_addr){{1, 2, 3, (uint8_t)rnd(256)}};
		m->seq = next_message++;
		m->age = 0;
		m->type = rnd(2) ? GN_MSG : GN_GAME_STATE;
		m->len = (uint8_t)(rnd(3) ? length : rnd(length + 1));
		m->is_signed = rnd(2);
		for (size_t i = 0; i < m->len; i++) {
			after.message[at].text[i] = (uint8_t)rnd(256);
		}
		assert(gn_storage_store(&running, m, after.message[at].text));
	} else if (what < 90) {
		after.message[at].msg.age += rnd(3) * 21600;
		gn_storage_store_age(&running, after.message[at].msg.seq, after.message[at].msg.age);
	} else {
		after.message[at].used = false;
		gn_storage_settled(&running, after.message[at].msg.seq);
	}
}

/* The most there can ever be: all tables full, every number in a record of its
 * own, and then a peer that has nearly all of them is stored again. */
static void worst_case(uint32_t bad)
{
	sectors = GN_STORAGE_SECTORS_MIN;
	memset(chip, 0, sizeof(chip));
	memset(broken, 0, sizeof(broken));
	for (uint32_t i = 0; i < bad; i++) {
		broken[3 + 5 * i] = true;
	}
	memset(&before, 0, sizeof(before));
	before.seq = 1;
	after = before;
	read_back(true);
	after.links = GN_MAX_LINKS;
	assert(gn_storage_set_links(&running, after.link, after.links));
	for (uint32_t i = 0; i < GN_MAX_PEERS; i++) {
		after.used[i] = true;
		after.peer[i].seen = true;
		show_auth();
		gn_storage_store_peer(&running, (uint8_t)i, &after.peer[i]);
	}
	for (uint32_t i = 0; i < MESSAGES_MAX; i++) {
		struct gn_message *m = &after.message[i].msg;

		after.message[i].used = true;
		m->seq = i + 1;
		m->type = GN_GAME_STATE;
		m->len = GN_PAYLOAD_MAX;
		assert(gn_storage_store(&running, m, after.message[i].text));
	}
	for (uint32_t i = 0; i < GN_MAX_KEPT; i++) {
		keep(i, GN_PAYLOAD_MAX);
	}
	assert(!gn_storage_keep(&running, &(struct gn_kept_message){0}, NULL));
	for (uint32_t i = 0; i < GN_MAX_DELIVERED_NUMBERS; i++) {
		const uint32_t slot = i % 20 ? 7 : i % GN_MAX_PEERS;

		add_number(slot, 10 + i);
		show_auth();
		gn_storage_store_delivered(&running, (uint8_t)slot, 10 + i);
	}
	for (uint32_t i = 0; i < 300; i++) {
		after.peer[7].highest++;
		show_auth();
		gn_storage_store_peer(&running, 7, &after.peer[7]);
		sort(&after);
		before = after;
		read_back(false);
		assert(equal(&found, &before));
		/* Back to one record for each. */
		if (i % 10 == 0) {
			remove_numbers(7, 0);
			after.peer[7].highest++;
			show_auth();
			gn_storage_store_peer(&running, 7, &after.peer[7]);
			while (after.numbers < GN_MAX_DELIVERED_NUMBERS) {
				const uint32_t seq = 2000 + rnd(1000000);

				add_number(7, seq);
				show_auth();
				gn_storage_store_delivered(&running, 7, seq);
			}
		}
	}
}

/* No number is given twice, even when nothing is left of the last message. */
static void numbers_go_on(void)
{
	sectors = GN_STORAGE_SECTORS_MIN;
	memset(chip, 0, sizeof(chip));
	memset(broken, 0, sizeof(broken));
	memset(&after, 0, sizeof(after));
	after.seq = 1;
	read_back(true);
	keep(0, 10);
	assert(gn_storage_drop(&running, 1));
	for (uint32_t i = 0; i < 3 * sectors * GN_SECTOR_SIZE / 20; i++) {
		gn_storage_store_week(&running, 1);
	}
	read_back(true);
	assert(found.last_id == 1);
}

static volatile uint32_t cuts, kept_old;

static void run(uint32_t size, uint32_t steps, uint32_t peers, uint32_t messages, uint32_t numbers, uint32_t length,
		uint32_t cut_every, uint32_t bad)
{
	volatile uint32_t step = 0;

	sectors = size;
	memset(broken, 0, sizeof(broken));
	memset(erased, 0, sizeof(erased));
	memset(&before, 0, sizeof(before));
	before.seq = 1;
	for (size_t i = 0; i < sizeof(chip); i++) {
		(&chip[0][0])[i] = (uint8_t)(rnd(2) ? 0xFF : rnd(256)); /* whatever was there */
	}
	while (bad) {
		const uint32_t pick = rnd(size);

		bad -= !broken[pick];
		broken[pick] = true;
	}
	cut_in = 0;
	after = before;
	read_back(true);
	assert(equal(&found, &before));

	if (setjmp(power)) {
		/* Nothing is written until the next operation, so a cut while
		 * starting changes nothing. */
		sort(&after);
		cut_in = 0;
		read_back(true);
		cuts++;
		if (equal(&found, &before)) {
			kept_old++;
			after = before;
		} else {
			assert(equal(&found, &after));
			before = after;
		}
	}
	while (step < steps) {
		step++;
		if (cut_every && cut_in == 0) {
			cut_in = 1 + rnd(cut_every);
		}
		operate(peers, messages, numbers, length);
		sort(&after);
		before = after;
		if (rnd(100) == 0) {
			read_back(false);
			assert(equal(&found, &before));
		}
		if (rnd(5) == 0) {
			const uint32_t i = rnd(MESSAGES_MAX);
			uint8_t text[GN_PAYLOAD_MAX];

			if (before.message[i].used) {
				assert(gn_storage_load(&running, before.message[i].msg.seq, text));
				assert(memcmp(text, before.message[i].text, before.message[i].msg.len) == 0);
			}
		}
	}
	cut_in = 0;
	read_back(true);
	assert(equal(&found, &before));
}

int main(void)
{
	uint32_t least = UINT32_MAX, most = 0;

	worst_case(0);
	worst_case(2);
	numbers_go_on();
	/* Little to store and frequent cuts, */
	run(GN_STORAGE_SECTORS_MIN, 40000, 5, 4, 60, 60, 12, 0);
	/* also with sectors that do not hold what is written, */
	run(GN_STORAGE_SECTORS_MIN + 3, 40000, 5, 4, 60, 60, 12, 2);
	/* everything full, in as little space as is allowed, */
	run(GN_STORAGE_SECTORS_MIN, 12000, GN_MAX_PEERS, MESSAGES_MAX, GN_MAX_DELIVERED_NUMBERS, GN_PAYLOAD_MAX, 60, 0);
	run(GN_STORAGE_SECTORS_MIN + 2, 12000, GN_MAX_PEERS, MESSAGES_MAX, GN_MAX_DELIVERED_NUMBERS, GN_PAYLOAD_MAX, 60, 2);
	/* seldom, so that the same device runs for long, */
	run(GN_STORAGE_SECTORS_MIN, 30000, 40, 12, 600, GN_PAYLOAD_MAX, 20000, 0);
	run(GN_STORAGE_SECTORS_MIN + 4, 30000, GN_MAX_PEERS, MESSAGES_MAX, 900, 100, 20000, 1);
	/* Mostly before the record was complete, sometimes just after. */
	assert(cuts > 5000 && cuts - kept_old > 50);
	/* and without any, to see that all sectors wear alike. */
	run(SECTORS_MAX, 20000, 50, 8, 200, 100, 0, 0);
	for (uint32_t i = 0; i < SECTORS_MAX; i++) {
		least = erased[i] < least ? erased[i] : least;
		most = erased[i] > most ? erased[i] : most;
	}
	assert(least >= 3 && most - least <= 1);
	puts("stress_storage: ok");
	return 0;
}
