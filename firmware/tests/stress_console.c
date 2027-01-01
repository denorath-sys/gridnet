/* SPDX-License-Identifier: GPL-3.0-only */
/* Whole Terminals: flash, keys, node, inbox and console on one side of a bad
 * UART, and on the other what the main processor would do. Either side reboots
 * at any moment, the ESP32-C3 also in the middle of writing to flash. In the end
 * every message must have arrived once, and its sender know. */
#undef NDEBUG
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "disk.h"
#include "post.h"
#include "screen.h"

#define DEVICES 3
#define SECTORS 28
#define LINE_SIZE 8192
#define NOTES_MAX 400
#define AIR_MAX 256

static uint32_t state = 1;

static uint32_t rnd(uint32_t below)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % below;
}

struct line {
	size_t from, to;
	uint8_t data[LINE_SIZE];
};

struct sent {
	uint32_t what; /* written into the text */
	unsigned whom;
};

struct device {
	unsigned me;
	/* the ESP32-C3 */
	uint8_t chip[SECTORS][GN_SECTOR_SIZE];
	struct gn_storage storage;
	struct gn_auth auth;
	struct gn_node node;
	struct gn_inbox inbox;
	struct gn_wireless wireless;
	struct gn_console console;
	bool must_restart, is_up;
	/* the wire */
	struct line to_radio, to_screen;
	/* the main processor */
	struct gn_screen screen;
	struct gn_archive archive;
	struct gn_post post;
	uint8_t news;
	struct gn_reply last;
	uint8_t last_bytes[256];
	unsigned replies, lives, silences;
	struct disk disk;
	/* What the user remembers, to compare with the archive. */
	struct sent sent[NOTES_MAX];
	unsigned sent_count;
};

static struct device device[DEVICES];
static struct gn_adapter adapter;
static int64_t now;
static uint32_t noise;   /* one byte in so many is hit; 0: none */
static uint32_t air_loss; /* percent */
static bool forged; /* the UART carries what nobody sent */
static bool by_hand;	 /* the test asks, not the program below */
static unsigned radio_reboots, screen_reboots, screen_cuts, cuts, paired, checked, troubles;
static struct {
	unsigned from;
	bool pairing;
	size_t len;
	uint8_t data[GN_PACKET_MAX];
} air[AIR_MAX];
static size_t air_from, air_to;

/* ---------------------------------- flash --------------------------------- */

static uint32_t cut_in; /* programmings and erasures until the power fails */
static jmp_buf power;

static void maybe_cut(void)
{
	if (cut_in && --cut_in == 0) {
		cuts++;
		longjmp(power, 1);
	}
}

static bool on_read(void *ctx, uint32_t addr, void *data, size_t len)
{
	struct device *d = ctx;

	memcpy(data, &d->chip[0][0] + addr, len);
	return true;
}

static bool on_erase(void *ctx, uint32_t sector)
{
	struct device *d = ctx;

	maybe_cut();
	memset(d->chip[sector], 0xFF, GN_SECTOR_SIZE);
	maybe_cut();
	return true;
}

static bool on_program(void *ctx, uint32_t addr, const void *data, size_t len)
{
	struct device *d = ctx;

	maybe_cut();
	if (cut_in == 1 && rnd(2)) {
		memcpy(&d->chip[0][0] + addr, data, rnd((uint32_t)len)); /* and then it fails */
		maybe_cut();
	}
	memcpy(&d->chip[0][0] + addr, data, len);
	maybe_cut();
	return true;
}

/* ---------------------------------- wires --------------------------------- */

static void push(struct line *l, uint8_t byte)
{
	l->data[l->to] = byte;
	l->to = (l->to + 1) % LINE_SIZE;
	assert(l->to != l->from);
}

static void on_wire(struct line *l, const uint8_t *data, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (!noise || rnd(noise)) {
			push(l, data[i]);
		} else if (rnd(3)) { /* or else it is lost */
			push(l, (uint8_t)rnd(256));
		}
	}
}

static void radio_writes(void *ctx, const uint8_t *data, size_t len)
{
	on_wire(&((struct device *)ctx)->to_screen, data, len);
}

static void screen_writes(void *ctx, const uint8_t *data, size_t len)
{
	on_wire(&((struct device *)ctx)->to_radio, data, len);
}

static void on_air(unsigned from, bool pairing, const uint8_t *data, size_t len)
{
	air[air_to].from = from;
	air[air_to].pairing = pairing;
	air[air_to].len = len;
	memcpy(air[air_to].data, data, len);
	air_to = (air_to + 1) % AIR_MAX;
	assert(air_to != air_from);
}

/* ------------------------------ the ESP32-C3 ------------------------------ */

static struct gn_addr address_of(unsigned i)
{
	return (struct gn_addr){{1, 1, 1, (uint8_t)(i + 1)}};
}

static void on_transmit(void *ctx, enum gn_interface iface, const uint8_t *data, size_t len, struct gn_claim claim)
{
	(void)iface, (void)claim;
	on_air(((struct device *)ctx)->me, false, data, len);
}

static uint32_t on_airtime(void *ctx, enum gn_interface iface, size_t len)
{
	(void)ctx, (void)iface;
	return (uint32_t)len * 8;
}

static uint32_t on_random(void *ctx, uint32_t max)
{
	(void)ctx;
	return max == UINT32_MAX ? rnd(max) : rnd(max + 1);
}

static void on_random_bytes(void *ctx, uint8_t *out, size_t len)
{
	(void)ctx;
	while (len--) {
		*out++ = (uint8_t)rnd(256);
	}
}

#define D ((struct device *)ctx)
static enum gn_trust judge(void *ctx, const struct gn_packet *p) { return gn_auth_judge(&D->auth, p); }
static bool impersonates(void *ctx, const struct gn_packet *p) { return gn_auth_impersonates_us(&D->auth, p); }
static bool has_conflict(void *ctx, struct gn_addr a) { return gn_auth_has_conflict(&D->auth, a); }
static enum gn_freshness freshness(void *ctx, const struct gn_packet *p) { return gn_auth_freshness(&D->auth, p); }
static enum gn_freshness message_freshness(void *ctx, const struct gn_packet *p)
{
	return gn_auth_message_freshness(&D->auth, p);
}
static void message_kept(void *ctx, const struct gn_packet *p) { gn_auth_message_kept(&D->auth, p); }
static bool knows_key(void *ctx, struct gn_addr a) { return gn_auth_knows_key(&D->auth, a); }
static bool is_acquaintance(void *ctx, struct gn_addr a) { return gn_auth_is_acquaintance(&D->auth, a); }
static void sign(void *ctx, const struct gn_packet *p, uint8_t *s) { gn_auth_sign(&D->auth, p, s); }
static bool seal(void *ctx, const struct gn_packet *p, bool s, uint8_t *o) { return gn_auth_seal(&D->auth, p, s, o); }
static bool open(void *ctx, const struct gn_packet *p, uint8_t *o) { return gn_auth_open(&D->auth, p, o); }
static bool store(void *ctx, const struct gn_message *m, const uint8_t *t) { return gn_storage_store(&D->storage, m, t); }
static bool load(void *ctx, uint32_t seq, uint8_t *t) { return gn_storage_load(&D->storage, seq, t); }
static void store_age(void *ctx, uint32_t seq, uint32_t age) { gn_storage_store_age(&D->storage, seq, age); }
static bool store_seq(void *ctx, uint32_t seq) { return gn_storage_store_seq(&D->storage, seq); }
static void store_introduced(void *ctx) { gn_storage_store_introduced(&D->storage); }
static bool deliver(void *ctx, const struct gn_packet *p, enum gn_trust t) { return gn_inbox_deliver(&D->inbox, p, t); }
static void settled(void *ctx, uint32_t seq, bool ok) { gn_console_settled(&D->console, seq, ok); }
static void store_peer(void *ctx, uint8_t slot, const struct gn_peer_record *r)
{
	gn_storage_store_peer(&D->storage, slot, r);
}
static void store_delivered(void *ctx, uint8_t slot, uint32_t seq) { gn_storage_store_delivered(&D->storage, slot, seq); }
static void store_week(void *ctx, uint8_t hours) { gn_storage_store_week(&D->storage, hours); }
static void on_conflict(void *ctx, struct gn_addr a, const uint8_t *known, const uint8_t *offered)
{
	gn_console_conflict(&D->console, a, known, offered);
}
static void send_pairing(void *ctx, const uint8_t *frame, size_t len) { on_air(D->me, true, frame, len); }
static void on_paired(void *ctx, const struct gn_pairing_link *link)
{
	(void)ctx;
	assert(memcmp(link->key, adapter.own.key, GN_KEY_SIZE) == 0);
	paired++;
}
static void on_restart(void *ctx) { D->must_restart = true; }
#undef D
/* Its keyboard is tried in stress_unit. */
static void on_keys(void *ctx) { (void)ctx; }
static void on_keys_id(void *ctx, const uint8_t id[8]) { (void)ctx, (void)id; }
static void on_no_key(void *ctx, uint32_t key, bool repeated) { (void)ctx, (void)key, (void)repeated; }

static void boot_radio(struct device *d)
{
	const struct gn_flash flash = {d, SECTORS, on_read, on_erase, on_program};
	const struct gn_auth_callbacks auth_cb = {d, store_peer, store_delivered, store_week, on_conflict};
	const struct gn_console_config console = {&d->node, &d->auth, &d->storage, &d->inbox, &d->wireless, d, radio_writes,
						  send_pairing, on_random_bytes, on_paired, on_restart};
	const struct gn_wireless_host wireless = {d, on_keys, on_keys_id, on_keys, on_keys, on_no_key, on_keys};
	static struct gn_node_config cfg;
	uint8_t seed[GN_SEED_SIZE];
	static const uint8_t rom[] = "ESP-ROM:esp32c3-api1-20210207\r\nrst:0x1 (POWERON)";

	memset(&cfg, 0, sizeof(cfg));
	d->must_restart = false;
	d->is_up = false;
	on_wire(&d->to_screen, rom, sizeof(rom) - 1);
	assert(gn_storage_mount(&d->storage, &flash));
	if (!gn_storage_identity(&d->storage, &cfg.address, seed)) {
		on_random_bytes(NULL, seed, sizeof(seed));
		memset(&cfg.address, 0, sizeof(cfg.address));
		assert(gn_storage_set_identity(&d->storage, cfg.address, seed));
	}
	gn_auth_init(&d->auth, cfg.address, seed, &auth_cb);
	gn_storage_load_auth(&d->storage, &d->auth);
	memcpy(cfg.public_key, gn_auth_public_key(&d->auth), GN_KEY_SIZE);
	on_random_bytes(NULL, cfg.hash_key, sizeof(cfg.hash_key));
	gn_storage_load_config(&d->storage, &cfg);
	cfg.cb = (struct gn_node_callbacks){
		.ctx = d, .transmit = on_transmit, .airtime = on_airtime, .random = on_random, .judge = judge,
		.impersonates_us = impersonates, .has_conflict = has_conflict, .freshness = freshness,
		.message_freshness = message_freshness, .message_kept = message_kept, .knows_key = knows_key,
		.is_acquaintance = is_acquaintance, .sign = sign, .seal = seal, .open = open, .store = store,
		.load = load, .store_age = store_age, .store_seq = store_seq, .store_introduced = store_introduced,
		.deliver = deliver, .settled = settled};
	memset(&d->inbox, 0, sizeof(d->inbox));
	d->inbox.storage = &d->storage;
	d->inbox.auth = &d->auth;
	d->inbox.arrived = gn_console_arrived;
	d->inbox.ctx = &d->console;
	gn_inbox_resume(&d->inbox);
	gn_node_init(&d->node, &cfg, now);
	gn_console_init(&d->console, &console, now);
	gn_wireless_init(&d->wireless, &wireless);
	if (cfg.address.b[0]) {
		gn_node_attach(&d->node, GN_MESH, 1, now);
		gn_storage_resume(&d->storage, &d->node, now);
		d->is_up = true;
	}
}

/* Runs whatever the ESP32-C3 has to do now. The power may fail in it. */
static void radio(struct device *d, const uint8_t *packet, size_t len, bool pairing)
{
	uint8_t copy[GN_PACKET_MAX];

	if (setjmp(power)) {
		radio_reboots++;
		cut_in = 0;
		boot_radio(d);
		return;
	}
	if (packet && pairing) {
		gn_console_pairing(&d->console, packet, len, (int8_t)(-40 - (int)rnd(3)), now);
	} else if (packet && d->is_up) {
		memcpy(copy, packet, len);
		gn_node_receive(&d->node, GN_MESH, copy, len, now);
	}
	while (d->to_radio.from != d->to_radio.to) {
		const uint8_t byte = d->to_radio.data[d->to_radio.from];

		d->to_radio.from = (d->to_radio.from + 1) % LINE_SIZE;
		gn_console_push(&d->console, byte, now);
	}
	if (d->is_up) {
		gn_node_run(&d->node, now);
	}
	gn_console_run(&d->console, now);
	assert(gn_console_next(&d->console) > now);
	if (d->must_restart) {
		boot_radio(d);
	}
}

/* --------------------------- the main processor --------------------------- */

static void text_for(uint8_t text[40], uint32_t what, size_t *len)
{
	*len = what % 7 ? 4 + what % 36 : 4;
	memset(text, 0, 40); /* zeros are what COBS has to deal with */
	for (int i = 0; i < 4; i++) {
		/* Every fourth is the same as the one before it. */
		text[i] = (uint8_t)(what >> (8 * i));
	}
}

/* Whom it is from and to, and in pairs with equal text. */
static uint32_t what_of(unsigned from, unsigned to, unsigned count)
{
	return from << 24 | to << 16 | count / 2;
}

static void on_reply(void *ctx, const struct gn_reply *r)
{
	struct device *d = ctx;

	d->replies++;
	d->last = *r;
	if (r->status == GN_OK && r->kind == GN_NEXT) {
		assert(r->is.mail.text + r->is.mail.len <= d->screen.line.buf + GN_WIRE_MAX);
	}
	assert(r->status != GN_OK || r->kind != GN_PAIR_STATE || r->is.pairing.count <= GN_SCREEN_FOUND);
	if (by_hand) {
		memcpy(d->last_bytes, d->screen.line.buf, sizeof(d->screen.line.buf));
		return;
	}
	assert(gn_post_reply(&d->post, r, now));
}

static void on_news(void *ctx, uint8_t news)
{
	struct device *d = ctx;

	d->news = news;
	gn_post_news(&d->post, news);
}

static void on_live(void *ctx, struct gn_addr src, uint8_t type, enum gn_trust trust, const uint8_t *text, size_t len)
{
	(void)src;
	assert(forged || (type == GN_GAME_STATE && trust == GN_TRUST_UNSIGNED && len == 3 && memcmp(text, "\0e4", 3) == 0));
	((struct device *)ctx)->lives++;
}

static void on_other_key(void *ctx, uint32_t key, bool repeated) { (void)ctx, (void)key, (void)repeated; }
static void on_silent(void *ctx, bool silent)
{
	((struct device *)ctx)->silences += silent;
}

static void on_mismatch(void *ctx, uint8_t version)
{
	(void)ctx, (void)version;
	assert(noise || forged);
}

static uint32_t on_time(void *ctx)
{
	(void)ctx;
	return (uint32_t)(now / 1000);
}

static bool on_installed(void *ctx, const struct gn_app_name *app)
{
	(void)ctx, (void)app;
	return true;
}

static bool on_named(void *ctx, struct gn_addr who)
{
	(void)ctx, (void)who;
	return false;
}

static void on_changed(void *ctx, uint8_t box)
{
	(void)ctx;
	assert(box < GN_BOXES || box == GN_NO_BOX);
}

static void on_trouble(void *ctx, bool trouble)
{
	struct device *d = ctx;

	assert(!trouble || d->disk.cut == 0 || d->disk.broken);
	troubles += trouble;
}

static void boot_screen(struct device *d)
{
	const struct gn_screen_callbacks cb = {d, screen_writes, on_reply, on_news, on_live, on_other_key, on_silent, on_mismatch};
	const struct gn_post_callbacks post = {d, on_time, on_installed, on_named, on_changed, on_trouble};
	const struct gn_fs fs = disk_fs(&d->disk);

	d->news = 0;
	d->disk.cut = -1;
	d->disk.broken = false;
	assert(gn_archive_load(&d->archive, &fs));
	gn_screen_init(&d->screen, &cb, now);
	gn_post_init(&d->post, &d->archive, &d->screen, &post);
}

/* ---------------------------------- time ---------------------------------- */

static void adapter_sends(void *ctx, const uint8_t *frame, size_t len)
{
	(void)ctx;
	on_air(DEVICES, true, frame, len);
}

static void run(int64_t until)
{
	while (now < until) {
		int64_t next = until;
		bool quiet = true;

		if (air_from != air_to) {
			const size_t at = air_from;

			air_from = (air_from + 1) % AIR_MAX;
			for (unsigned i = 0; i < DEVICES; i++) {
				if (i != air[at].from && rnd(100) >= air_loss) {
					radio(&device[i], air[at].data, air[at].len, air[at].pairing);
				}
			}
			if (air[at].pairing && air[at].from != DEVICES) {
				gn_adapter_receive(&adapter, air[at].data, air[at].len, now);
			}
		}
		for (unsigned i = 0; i < DEVICES; i++) {
			struct device *d = &device[i];

			radio(d, NULL, 0, false);
			while (d->to_screen.from != d->to_screen.to) {
				const uint8_t byte = d->to_screen.data[d->to_screen.from];

				d->to_screen.from = (d->to_screen.from + 1) % LINE_SIZE;
				gn_screen_push(&d->screen, byte, now);
			}
			gn_screen_run(&d->screen, now);
			if (!by_hand) {
				gn_post_run(&d->post, now);
				if (d->disk.cut == 0) { /* the power has failed in the middle of storing */
					screen_cuts++;
					d->to_screen.from = d->to_screen.to;
					boot_screen(d);
				}
			}
			quiet = quiet && d->to_radio.from == d->to_radio.to;
			next = gn_console_next(&d->console) < next ? gn_console_next(&d->console) : next;
			next = gn_screen_next(&d->screen) < next ? gn_screen_next(&d->screen) : next;
			if (d->is_up) {
				next = gn_node_next(&d->node) < next ? gn_node_next(&d->node) : next;
			}
		}
		now = !quiet || air_from != air_to || next <= now ? now + 1 : next;
	}
}

/* Ask by hand and wait for the answer. */
static const struct gn_reply *answer(struct device *d, bool asked)
{
	const unsigned before = d->replies;

	assert(asked);
	for (int i = 0; d->replies == before; i++) {
		assert(i < 1000);
		run(now + 100);
	}
	return &d->last;
}

/* ---------------------------------- tests --------------------------------- */

static void power_on(void)
{
	for (unsigned i = 0; i < DEVICES; i++) {
		disk_clear(&device[i].disk);
		memset(&device[i], 0, sizeof(device[i]));
		memset(device[i].chip, 0xFF, sizeof(device[i].chip));
		device[i].me = i;
		boot_radio(&device[i]);
		boot_screen(&device[i]);
	}
}

static void address_devices(void)
{
	by_hand = true;
	for (unsigned i = 0; i < DEVICES; i++) {
		struct device *d = &device[i];

		assert(answer(d, gn_screen_fetch(&d->screen, 0, now))->status == GN_NO_ADDRESS);
		assert(answer(d, gn_screen_ask(&d->screen, GN_STATUS, now))->status == GN_OK);
		assert(d->last.is.status.address.b[0] == 0 && d->last.is.status.iface[GN_MESH].state == 0);
		assert(answer(d, gn_screen_set_address(&d->screen, (struct gn_addr){{0}}, now))->status == GN_BAD);
		assert(answer(d, gn_screen_set_address(&d->screen, address_of(i), now))->status == GN_OK);
		run(now + 3000);
		assert(answer(d, gn_screen_ask(&d->screen, GN_STATUS, now))->status == GN_OK);
		assert(memcmp(d->last.is.status.address.b, address_of(i).b, 4) == 0);
		assert(d->last.is.status.iface[GN_MESH].state == 2 && d->last.is.status.iface[GN_PLC].state == 0);
	}
	run(now + 900000);
	assert(answer(&device[0], gn_screen_ask(&device[0].screen, GN_STATUS, now))->is.status.iface[GN_MESH].neighbours ==
	       DEVICES - 1);
}

/* How often `what` is in the archive of `d`, received (or sent and acknowledged). */
static unsigned in_archive(struct device *d, unsigned peer, uint32_t what, bool own)
{
	const uint8_t box = gn_archive_find(&d->archive, address_of(peer));
	struct gn_letter l;
	uint8_t text[GN_LETTER_MAX], expected[40];
	size_t len;
	unsigned found = 0;

	text_for(expected, what, &len);
	for (unsigned i = 0; gn_archive_letter(&d->archive, box, i, &l, text); i++) {
		found += l.state == (own ? GN_LETTER_DELIVERED : GN_LETTER_RECEIVED) && l.len == len &&
			 !memcmp(text, expected, len);
		assert(own || l.state != GN_LETTER_RECEIVED || l.trust == GN_TRUST_PINNED);
	}
	return found;
}

/* Messages in all directions while everything goes wrong. */
static void messages(unsigned count, uint32_t reboots)
{
	unsigned written = 0, open = 1, whose;

	by_hand = false;
	for (int64_t round = 0; open; round++) {
		assert(round < 200000);
		if (written < count && rnd(12) == 0 && !device[whose = rnd(DEVICES)].disk.broken) {
			struct device *d = &device[whose];
			const unsigned whom = (d->me + 1 + rnd(DEVICES - 1)) % DEVICES;
			unsigned before = 0;
			uint8_t text[40];
			size_t len;

			for (unsigned i = 0; i < d->sent_count; i++) {
				before += d->sent[i].whom == whom;
			}
			text_for(text, what_of(d->me, whom, before), &len);
			const uint32_t number = d->archive.number;
			struct gn_letter l;
			uint8_t stored[GN_LETTER_MAX];
			bool ok = gn_archive_compose(&d->archive, address_of(whom), text[0] & 1, 0, text, len);

			if (!ok && d->disk.cut == 0) { /* stored or not, the archive says which */
				screen_cuts++;
				d->to_screen.from = d->to_screen.to;
				boot_screen(d);
				ok = gn_archive_letter(&d->archive, gn_archive_find(&d->archive, address_of(whom)), 0, &l,
						       stored) &&
				     l.number > number && l.state == GN_LETTER_UNSENT && l.len == len &&
				     !memcmp(stored, text, len);
			}
			if (ok) {
				d->sent[d->sent_count].whom = whom;
				d->sent[d->sent_count++].what = what_of(d->me, whom, before);
				written++;
			}
		}
		if (reboots && written < count) {
			struct device *d = &device[rnd(DEVICES)];

			if (rnd(reboots) == 0) {
				d->to_screen.from = d->to_screen.to; /* what it did not read is lost */
				boot_screen(d);
				screen_reboots++;
			}
			if (rnd(reboots) == 0) {
				d->disk.cut = 1 + rnd(10);
			}
			d->disk.broken = d->disk.broken ? rnd(20) : rnd(reboots) == 0;
			if (rnd(reboots) == 0) {
				cut_in = 1 + rnd(6);
			}
			if (rnd(reboots) == 0) {
				d->to_radio.from = d->to_radio.to;
				boot_radio(d);
				radio_reboots++;
			}
		} else {
			cut_in = 0;
			for (unsigned i = 0; i < DEVICES; i++) {
				device[i].disk.cut = -1;
				device[i].disk.broken = false;
			}
		}
		run(now + (rnd(4) ? rnd(30) : rnd(20000)));
		for (unsigned i = 0; i < DEVICES; i++) { /* nobody writes while the power is off */
			if (device[i].disk.cut == 0) {
				boot_screen(&device[i]);
			}
		}
		open = written < count;
		for (unsigned i = 0; i < DEVICES; i++) {
			for (unsigned k = 0; k < GN_BOXES; k++) {
				open |= device[i].archive.box[k].pending > 0;
			}
		}
	}
	run(now + 120000);
	for (unsigned i = 0; i < DEVICES; i++) {
		struct device *d = &device[i];

		assert(d->node.outbox_count == 0 && d->console.outcomes == 0);
		assert(!(d->console.news & (GN_NEWS_MAIL | GN_NEWS_OUTCOME)));
		for (size_t k = 0; k < GN_MAX_OUTBOX; k++) {
			assert(d->storage.message[k].at == 0);
		}
		for (size_t k = 0; k < GN_MAX_KEPT; k++) {
			assert(d->storage.kept[k].id == 0);
		}
		/* As many of each text as were sent; they come in pairs. */
		for (unsigned k = 0; k < d->sent_count; k++) {
			const struct sent *m = &d->sent[k];
			unsigned sent = 0;

			for (unsigned j = 0; j < d->sent_count; j++) {
				sent += d->sent[j].what == m->what;
			}
			assert(in_archive(d, m->whom, m->what, true) == sent);
			assert(in_archive(&device[m->whom], i, m->what, false) == sent);
		}
	}
	for (unsigned i = 0; i < DEVICES; i++) { /* or the boxes would be full: they hold 128 */
		checked += device[i].sent_count;
		device[i].sent_count = 0;
		disk_clear(&device[i].disk);
		boot_screen(&device[i]);
	}
}

/* Applications: what they send arrives for those they are for, once and in order. */
static void applications(void)
{
	static const struct gn_app_name chess = {"CHESS"};
	struct device *d = &device[0], *e = &device[1];
	struct gn_letter l;
	uint8_t text[GN_LETTER_MAX];
	const uint8_t box = GN_BOX_CALLS;

	by_hand = false;
	assert(gn_archive_compose(&e->archive, address_of(0), false, 0, text, 0)); /* now 0 is no stranger to 1 */
	run(now + 600000);
	for (uint8_t i = 0; i < 50; i++) {
		const uint8_t move[] = {'e', i, 0, i / 2};

		assert(gn_post_app_send(&d->post, &chess, address_of(1), move, 4));
		assert(!gn_post_app_send(&d->post, &chess, address_of(1), move, 4)); /* one at a time */
		run(now + 3000);
		assert(!d->post.app.waiting);
	}
	run(now + 600000);
	assert(!gn_post_app_send(&d->post, &chess, address_of(1), text, 207));
	assert(gn_post_app_send(&d->post, &chess, (struct gn_addr){{255, 255, 255, 255}}, (const uint8_t *)"who?", 4));
	run(now + 600000);
	assert(gn_archive_letter(&e->archive, box, 0, &l, text) && l.len == 4 && !memcmp(text, "who?", 4));
	for (uint8_t i = 0; i < 50; i++) {
		assert(gn_archive_take(&e->archive, &chess, &l, text) && l.len == 4 && text[1] == i);
		assert(memcmp(l.who.b, address_of(0).b, 4) == 0);
	}
	assert(!gn_archive_has(&e->archive, &chess) && d->node.outbox_count == 0 && d->console.outcomes == 0);
}

static bool on_keep(void *ctx, const struct gn_pairing_link *own, struct gn_addr whom, const uint8_t *key)
{
	(void)ctx, (void)own;
	return memcmp(whom.b, address_of(0).b, 4) == 0 && memcmp(key, gn_auth_public_key(&device[0].auth), 32) == 0;
}

static enum gn_pairing_step wait_for(struct device *d, enum gn_pairing_step step)
{
	for (int i = 0; i < 100 && answer(d, gn_screen_ask(&d->screen, GN_PAIR_STATE, now))->is.pairing.step != step; i++) {
		run(now + 500);
	}
	return d->last.is.pairing.step;
}

static void pairing(void)
{
	const struct gn_adapter_callbacks cb = {NULL, adapter_sends, on_random_bytes, on_keep};
	struct device *d = &device[0];
	uint8_t key[GN_KEY_SIZE], id[8];
	char code[5] = "1111";

	by_hand = true;
	paired = 0;
	memset(key, 77, sizeof(key));
	gn_adapter_init(&adapter, key, NULL, &cb, now);
	assert(answer(d, gn_screen_enter(&d->screen, code, now))->status == GN_BAD); /* nobody asked for one */
	assert(answer(d, gn_screen_ask(&d->screen, GN_PAIR_SEEK, now))->status == GN_OK);
	run(now + 4000);
	assert(wait_for(d, GN_PAIR_SEEKING) == GN_PAIR_SEEKING);
	assert(d->last.is.pairing.count == 1 && !d->last.is.pairing.found[0].owned);
	assert(d->last.is.pairing.found[0].strength <= -40 && d->last.is.pairing.found[0].strength > -43);
	memcpy(id, d->last.is.pairing.found[0].id, 8);
	assert(memcmp(id, adapter.id, 8) == 0);
	for (int right = 0; right < 2; right++) {
		assert(answer(d, gn_screen_choose(&d->screen, id, false, now))->status == GN_OK);
		assert(wait_for(d, GN_PAIR_CODE) == GN_PAIR_CODE);
		assert(answer(d, gn_screen_enter(&d->screen, "1x11", now))->status == GN_BAD);
		for (int i = 0; i < 4; i++) {
			code[i] = (char)('0' + (right ? adapter.code[i] : adapter.code[i] % 6 + 1));
		}
		assert(answer(d, gn_screen_enter(&d->screen, code, now))->status == GN_OK);
		assert(wait_for(d, right ? GN_PAIR_DONE : GN_PAIR_WRONG) == (right ? GN_PAIR_DONE : GN_PAIR_WRONG));
	}
	assert(paired == 1);
	assert(answer(d, gn_screen_ask(&d->screen, GN_STATUS, now))->is.status.adapters == 1);
	assert(answer(d, gn_screen_peer(&d->screen, adapter.own.address, now))->status == GN_OK);
	assert(d->last.is.peer.acquaintance && d->last.is.peer.fingerprint);
	assert(answer(d, gn_screen_ask(&d->screen, GN_PAIR_STOP, now))->status == GN_OK);
	assert(wait_for(d, GN_PAIR_IDLE) == GN_PAIR_IDLE && d->last.is.pairing.count == 0);
}

/* Somebody else turns up with the address of device 1. */
static void conflicts(void)
{
	struct device *d = &device[0], *old = &device[1], *new = &device[2];
	uint8_t known[12], offered[12], key[32];
	bool seen = false;

	by_hand = true;
	assert(answer(d, gn_screen_conflict(&d->screen, 0, now))->status == GN_NONE);
	assert(answer(old, gn_screen_peer(&old->screen, address_of(1), now))->status == GN_OK);
	memcpy(known, old->last_bytes + 7, 12); /* what device 1 shows on its own screen */
	assert(answer(new, gn_screen_set_address(&new->screen, address_of(1), now))->status == GN_OK);
	run(now + 3000);
	assert(answer(new, gn_screen_peer(&new->screen, address_of(1), now))->status == GN_OK);
	memcpy(offered, new->last_bytes + 7, 12);
	for (int i = 0; i < 100 && !seen; i++) {
		run(now + 60000);
		seen = answer(d, gn_screen_conflict(&d->screen, 0, now))->status == GN_OK;
	}
	assert(seen && memcmp(d->last.is.conflict.addr.b, address_of(1).b, 4) == 0);
	assert(memcmp(d->last_bytes + 7, known, 12) == 0 && memcmp(d->last_bytes + 19, offered, 12) == 0);
	memcpy(key, d->last_bytes + 31, 32);
	assert(memcmp(key, gn_auth_public_key(&new->auth), 32) == 0);
	assert(answer(d, gn_screen_conflict(&d->screen, 1, now))->status == GN_NONE);
	/* Each of the two hears of the other, who claims its own address. */
	assert(answer(old, gn_screen_conflict(&old->screen, 0, now))->status == GN_OK);
	assert(memcmp(old->last.is.conflict.addr.b, address_of(1).b, 4) == 0);
	assert(memcmp(old->last_bytes + 7, known, 12) == 0 && memcmp(old->last_bytes + 19, offered, 12) == 0);
	assert(answer(old, gn_screen_peer(&old->screen, address_of(1), now))->is.peer.conflict);
	/* And of a second impostor, for somebody else. */
	assert(answer(new, gn_screen_set_address(&new->screen, address_of(0), now))->status == GN_OK);
	seen = false;
	for (int i = 0; i < 100 && !seen; i++) {
		run(now + 60000);
		seen = answer(old, gn_screen_conflict(&old->screen, 1, now))->status == GN_OK;
	}
	assert(seen && memcmp(old->last.is.conflict.addr.b, address_of(0).b, 4) == 0);
	assert(answer(old, gn_screen_conflict(&old->screen, 2, now))->status == GN_NONE);
	/* The user of device 0 says that the new one is right. */
	assert(answer(d, gn_screen_accept(&d->screen, address_of(50), key, now))->status == GN_NONE);
	assert(answer(d, gn_screen_accept(&d->screen, address_of(1), key, now))->status == GN_OK);
	assert(answer(d, gn_screen_peer(&d->screen, address_of(1), now))->status == GN_OK);
	assert(memcmp(d->last_bytes + 7, offered, 12) == 0);
}

static void the_rest(void)
{
	static uint8_t text[GN_PAYLOAD_MAX + 10];
	struct device *d = &device[0], *e = &device[1];
	uint32_t seq;

	by_hand = true;
	memset(text, 0xAA, sizeof(text));
	assert(answer(d, gn_screen_send(&d->screen, 0, address_of(1), GN_MSG, false, text, 215, now))->status == GN_TOO_LONG);
	assert(answer(d, gn_screen_send(&d->screen, 0, address_of(0), GN_MSG, false, text, 1, now))->status == GN_BAD);
	assert(answer(d, gn_screen_send(&d->screen, 0, address_of(1), GN_ACK, false, text, 1, now))->status == GN_BAD);
	assert(answer(d, gn_screen_broadcast(&d->screen, text, 135, now))->status == GN_TOO_LONG);
	/* The longest there is, in one piece. */
	assert(answer(d, gn_screen_send(&d->screen, 0, address_of(1), GN_MSG, false, text, 214, now))->status == GN_OK);
	seq = d->last.is.seq;
	/* The same again: known, unless we say that we know of that one. */
	assert(answer(d, gn_screen_send(&d->screen, seq - 1, address_of(1), GN_MSG, false, text, 214, now))->is.seq == seq);
	assert(answer(d, gn_screen_send(&d->screen, seq - 1, address_of(1), GN_MSG, true, text, 150, now))->is.seq != seq);
	assert(answer(d, gn_screen_send(&d->screen, seq, address_of(1), GN_MSG, false, text, 214, now))->is.seq != seq);
	assert(answer(d, gn_screen_broadcast(&d->screen, text, 134, now))->status == GN_OK);
	run(now + 900000);
	assert(e->news & GN_NEWS_MAIL);
	seq = 0;
	for (int i = 0; i < 4; i++) {
		assert(answer(e, gn_screen_fetch(&e->screen, seq, now))->status == GN_OK);
		assert(e->last.is.mail.id > seq && e->last_bytes[20] == 0xAA);
		seq = e->last.is.mail.id;
	}
	assert(answer(e, gn_screen_fetch(&e->screen, seq, now))->status == GN_NONE);
	run(now + 5000);
	assert(!(e->console.news & GN_NEWS_MAIL) && e->last.status == GN_NONE); /* seen, though still there */
	assert(answer(e, gn_screen_ask(&e->screen, GN_STATUS, now))->is.status.mail == 4);
	/* A move in a game does not wait. */
	assert(answer(e, gn_screen_send(&e->screen, 0, address_of(0), GN_GAME_STATE, false, (const uint8_t *)"\0e4", 3, now))
		       ->status == GN_OK);
	run(now + 5000);
	assert(d->lives == 1);
}

/* The outbox is full, as nobody is there, and also of outcomes that nobody
 * asks for. */
static void full(void)
{
	struct device *d = &device[0];
	const uint8_t x = 'x';

	by_hand = true;
	for (uint32_t i = d->node.outbox_count + d->console.outcomes; i < GN_MAX_OUTBOX; i++) {
		assert(answer(d, gn_screen_send(&d->screen, UINT32_MAX, address_of(i % 2 ? 1 : 99), GN_MSG, false, &x, 1,
						now))->status == GN_OK);
		run(now + 2000);
	}
	run(now + 900000);
	assert(d->console.outcomes > 0 && d->node.outbox_count > 0);
	assert(answer(d, gn_screen_send(&d->screen, UINT32_MAX, address_of(1), GN_MSG, false, &x, 1, now))->status == GN_FULL);
	assert(answer(d, gn_screen_ask(&d->screen, GN_OUTCOME, now))->is.outcome.acknowledged);
	assert(answer(d, gn_screen_told(&d->screen, d->last.is.outcome.seq, now))->status == GN_OK);
	assert(answer(d, gn_screen_send(&d->screen, UINT32_MAX, address_of(1), GN_MSG, false, &x, 1, now))->status == GN_OK);
	/* After seven days without an answer they are given up, and that is said. */
	run(now + 8 * 86400000LL);
	assert(d->node.outbox_count == 0 && d->console.outcomes == GN_MAX_OUTBOX);
	for (unsigned given_up = 0;; given_up += !d->last.is.outcome.acknowledged) {
		if (answer(d, gn_screen_ask(&d->screen, GN_OUTCOME, now))->status == GN_NONE) {
			assert(given_up > 5);
			break;
		}
		const struct gn_reply r = d->last;

		assert(answer(d, gn_screen_told(&d->screen, r.is.outcome.seq, now))->status == GN_OK);
		d->last = r;
	}
}

/* Anything at all on the wire, and well-formed nonsense. */
static void garbage(void)
{
	struct device *d = &device[0];

	by_hand = true;
	forged = true;
	for (int i = 0; i < 30000; i++) {
		uint8_t frame[GN_WIRE_MAX + 2];
		const size_t len = 2 + (rnd(3) ? rnd(16) : rnd(GN_WIRE_MAX - 1));
		const bool to_radio = rnd(2);

		for (size_t k = 0; k < len; k++) {
			frame[k] = (uint8_t)(rnd(3) ? rnd(256) : 0);
		}
		if (rnd(8)) {
			frame[0] = (uint8_t)((rnd(6) ? rnd(0x15) : 0x40 + rnd(2)) | (to_radio ? 0 : rnd(4) ? 0x80 : 0));
			frame[0] = frame[0] == GN_SET_ADDRESS ? GN_STATUS : frame[0];
		}
		if (!gn_screen_busy(&d->screen) && rnd(2)) {
			gn_screen_ask(&d->screen, (enum gn_wire_kind)(1 + rnd(0x14)), now);
		}
		if (!to_radio && rnd(3)) {
			frame[0] = d->screen.request[0] | GN_ANSWER;
			frame[1] = d->screen.number;
			frame[2] = (uint8_t)(rnd(3) ? GN_OK : rnd(9));
		}
		gn_wire_send(frame, len, to_radio ? screen_writes : radio_writes, d);
		if (rnd(4) == 0) {
			on_random_bytes(NULL, frame, sizeof(frame));
			on_wire(to_radio ? &d->to_radio : &d->to_screen, frame, sizeof(frame));
		}
		if (i % 8 == 0) {
			run(now + 1 + rnd(3) * 400);
		}
	}
}

/* Eleven Adapters in the building, and some answer twice. */
static void strongest_first(void)
{
	static const int8_t strength[] = {-70, -50, -90, -60, -50, -30, -85, -65, -40, -95, -80};
	struct device *d = &device[0];
	uint8_t here[14] = "GNP1\2";

	by_hand = true;
	assert(answer(d, gn_screen_ask(&d->screen, GN_PAIR_SEEK, now))->status == GN_OK);
	for (int twice = 0; twice < 2; twice++) {
		for (size_t i = 0; i < sizeof(strength); i++) {
			here[5] = (uint8_t)i;
			here[13] = i & 1;
			/* Number 5 is moving away, number 0 is coming closer. */
			gn_console_pairing(&d->console, here, sizeof(here),
					   (int8_t)(strength[i] + (twice && i == 5 ? -25 : twice && i == 0 ? 50 : 0)), now);
		}
	}
	assert(answer(d, gn_screen_ask(&d->screen, GN_PAIR_STATE, now))->is.pairing.count == GN_SCREEN_FOUND);
	{
		static const uint8_t order[] = {0, 8, 1, 4, 5, 3, 7, 10};

		for (size_t i = 0; i < GN_SCREEN_FOUND; i++) {
			assert(d->last_bytes[4 + 10 * i] == order[i]);
			assert(d->last.is.pairing.found[i].owned == (order[i] & 1));
		}
	}
	assert(answer(d, gn_screen_ask(&d->screen, GN_PAIR_STOP, now))->status == GN_OK);
}

/* Whoever reboots is told of everything there is. */
static void after_a_reboot(void)
{
	struct device *d = &device[1];

	by_hand = true;
	assert(answer(d, gn_screen_fetch(&d->screen, 0, now))->status == GN_OK);
	for (int which = 0; which < 2; which++) {
		assert(answer(d, gn_screen_fetch(&d->screen, UINT32_MAX, now))->status == GN_NONE);
		run(now + 3000);
		d->news = 0;
		run(now + 3000);
		assert(!(d->news & GN_NEWS_MAIL));
		if (which) {
			boot_radio(d);
		} else {
			boot_screen(d);
		}
		run(now + 3000);
		assert(d->news & GN_NEWS_MAIL && d->news & GN_NEWS_CONFLICT);
	}
}

/* An answer to an earlier question of the same kind is none to this one. */
static void late_answers(void)
{
	struct device *d = &device[1];
	uint8_t frame[7 + 2] = {GN_SEND | GN_ANSWER, 0, GN_OK, 0, 0, 0, 99};
	const uint8_t x = 'x';
	const unsigned before = d->replies;

	by_hand = true;
	assert(gn_screen_send(&d->screen, UINT32_MAX, address_of(0), GN_MSG, false, &x, 1, now));
	frame[1] = (uint8_t)(d->screen.number - 1);
	gn_wire_send(frame, 7, radio_writes, d);
	while (d->to_screen.from != d->to_screen.to) {
		gn_screen_push(&d->screen, d->to_screen.data[d->to_screen.from], now);
		d->to_screen.from = (d->to_screen.from + 1) % LINE_SIZE;
	}
	assert(d->replies == before && gn_screen_busy(&d->screen));
	run(now + 2000);
	assert(d->replies == before + 1 && d->last.status == GN_OK && d->last.is.seq != 99);
}

/* Answers of any length, whatever they claim to be. */
static void forged_answers(void)
{
	static const uint8_t kinds[] = {GN_STATUS, GN_OUTCOME, GN_PAIR_STATE, GN_NEXT, GN_PEER, GN_CONFLICT};
	struct device *d = &device[1];

	by_hand = true;
	for (size_t kind = 0; kind < sizeof(kinds); kind++) {
		for (size_t len = 0; len <= GN_WIRE_MAX - 3; len++) {
			uint8_t frame[GN_WIRE_MAX + 2] = {0};
			const unsigned before = d->replies;

			assert(gn_screen_ask(&d->screen, (enum gn_wire_kind)kinds[kind], now));
			d->to_radio.from = d->to_radio.to;
			frame[0] = kinds[kind] | GN_ANSWER;
			frame[1] = d->screen.number;
			gn_wire_send(frame, len + 3, radio_writes, d);
			while (d->to_screen.from != d->to_screen.to) {
				gn_screen_push(&d->screen, d->to_screen.data[d->to_screen.from], now);
				d->to_screen.from = (d->to_screen.from + 1) % LINE_SIZE;
			}
			assert(d->replies == before + 1);
		}
	}
}

/* The other side is not there, and comes back. */
static void silence(void)
{
	struct device *d = &device[1];

	by_hand = true;
	assert(gn_screen_ask(&d->screen, GN_STATUS, now) && !gn_screen_ask(&d->screen, GN_STATUS, now));
	d->silences = 0;
	for (int i = 0; i < 100; i++) {
		now += 100;
		d->to_radio.from = d->to_radio.to;
		gn_screen_run(&d->screen, now);
		assert(d->silences == (i >= 29));
	}
	run(now + 2000);
	assert(!gn_screen_busy(&d->screen) && !d->screen.silent && d->last.kind == GN_STATUS);
}

/* With an argument, another course of events. */
int main(int argc, char **argv)
{
	state = argc > 1 ? (uint32_t)atoi(argv[1]) : 1;
	power_on();
	address_devices();
	pairing();
	the_rest();
	strongest_first();
	silence();
	full();
	conflicts();
	late_answers();
	after_a_reboot();
	forged_answers();

	noise = 400;
	power_on();
	address_devices();
	pairing();
	conflicts();

	noise = 1000;
	air_loss = 10;
	power_on();
	address_devices();
	messages(200, 0);
	for (int i = 0; i < 4; i++) {
		messages(150, 40);
	}
	air_loss = 0;
	applications();
	assert(checked == 800 && radio_reboots > 100 && screen_reboots > 100 && cuts > 50 && screen_cuts > 50 && troubles > 20);
	noise = 0;
	air_loss = 0;
	garbage();
	printf("stress_console: ok, %u and %u reboots, %u and %u in the middle of storing\n", radio_reboots, screen_reboots, cuts,
	       screen_cuts);
	return 0;
}
