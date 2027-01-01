/* SPDX-License-Identifier: GPL-3.0-only */
#include "console.h"

#include <string.h>

#include "monocypher-ed25519.h"

#define NEWS_INTERVAL 1000 /* ms, until it was asked about */

static const struct gn_addr nobody = {{0, 0, 0, 0}};
static const struct gn_addr everyone = {{0xFF, 0xFF, 0xFF, 0xFF}};

static bool same(struct gn_addr a, struct gn_addr b)
{
	return memcmp(a.b, b.b, GN_ADDR_SIZE) == 0;
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static struct gn_addr get_addr(const uint8_t *p)
{
	return (struct gn_addr){{p[0], p[1], p[2], p[3]}};
}

/* ------------------------------ the answer -------------------------------- */

static void put(struct gn_console *c, const void *data, size_t len)
{
	if (len) {
		memcpy(c->answer + c->answer_len, data, len);
		c->answer_len = (uint8_t)(c->answer_len + len);
	}
}

static void put8(struct gn_console *c, uint8_t x)
{
	put(c, &x, 1);
}

static void put32(struct gn_console *c, uint32_t x)
{
	const uint8_t bytes[4] = {(uint8_t)(x >> 24), (uint8_t)(x >> 16), (uint8_t)(x >> 8), (uint8_t)x};

	put(c, bytes, 4);
}

static void put_fingerprint(struct gn_console *c, struct gn_addr addr, const uint8_t *key)
{
	uint8_t print[GN_FINGERPRINT_SIZE];

	gn_console_fingerprint(addr, key, print);
	put(c, print, sizeof(print));
}

static void put_found(struct gn_console *c, const struct gn_found_list *list)
{
	for (size_t i = 0; i < list->count; i++) {
		put(c, list->at[i].id, GN_FOUND_ID);
		put8(c, list->at[i].owned);
		put8(c, (uint8_t)list->at[i].strength);
	}
}

/* ---------------------------------- news ---------------------------------- */

static void tell(struct gn_console *c, enum gn_news what)
{
	c->news |= (uint8_t)what;
	c->news_at = INT64_MIN;
}

static void done(struct gn_console *c, enum gn_news what)
{
	c->news &= (uint8_t)~what;
}

void gn_console_changed(struct gn_console *c)
{
	tell(c, GN_NEWS_STATUS);
}

void gn_console_arrived(void *console, const struct gn_packet *pkt, enum gn_trust trust, uint32_t id)
{
	struct gn_console *c = console;
	uint8_t frame[GN_WIRE_MAX + 2] = {GN_LIVE, 0};

	if (id) {
		tell(c, GN_NEWS_MAIL);
	} else if (c->greeted) {
		memcpy(frame + 2, pkt->src.b, GN_ADDR_SIZE);
		frame[6] = pkt->type;
		frame[7] = (uint8_t)trust;
		if (pkt->payload_len) {
			memcpy(frame + 8, pkt->payload, pkt->payload_len);
		}
		gn_wire_send(frame, 8u + pkt->payload_len, c->cfg.write, c->cfg.ctx);
	}
}

void gn_console_settled(void *console, uint32_t seq, bool acknowledged)
{
	struct gn_console *c = console;

	if (c->outcomes == GN_MAX_OUTBOX) {
		gn_storage_settled(c->cfg.storage, seq); /* cannot be: see send() */
		return;
	}
	c->outcome[c->outcomes].seq = seq;
	c->outcome[c->outcomes++].acknowledged = acknowledged;
	tell(c, GN_NEWS_OUTCOME);
}

void gn_console_conflict(void *console, struct gn_addr addr, const uint8_t *known, const uint8_t *offered)
{
	struct gn_console *c = console;

	(void)known;
	if (same(addr, c->cfg.auth->address)) {
		if (c->impersonated && memcmp(c->impostor, offered, GN_KEY_SIZE) == 0) {
			return;
		}
		c->impersonated = true;
		memcpy(c->impostor, offered, GN_KEY_SIZE);
	}
	tell(c, GN_NEWS_CONFLICT);
}

/* ----------------------------- the other keyboard ------------------------- */

void gn_console_key(struct gn_console *c, uint32_t key, bool repeated)
{
	uint8_t frame[5 + 2] = {GN_KEY, 0, (uint8_t)(key >> 8), (uint8_t)key, repeated};

	if (c->greeted) {
		gn_wire_send(frame, 5, c->cfg.write, c->cfg.ctx);
	}
}

void gn_console_keys_changed(struct gn_console *c)
{
	if (c->keys_watched) {
		tell(c, GN_NEWS_KEYS);
	}
}

static void stop_keys(struct gn_console *c)
{
	c->keys_watched = false;
	gn_wireless_stop(c->cfg.wireless);
	done(c, GN_NEWS_KEYS);
}

/* --------------------------------- pairing -------------------------------- */

static void step(struct gn_console *c, enum gn_pairing_step to)
{
	c->step = (uint8_t)to;
	tell(c, GN_NEWS_PAIRING);
}

static void on_found(void *console, const uint8_t id[GN_PAIRING_ID_SIZE], bool owned)
{
	struct gn_console *c = console;

	if (gn_found_add(&c->found, id, owned, c->strength)) {
		tell(c, GN_NEWS_PAIRING);
	}
}

static bool remember(struct gn_console *c, const struct gn_pairing_link *link)
{
	struct gn_pairing_link links[GN_MAX_LINKS];
	const size_t count = gn_pairing_add_link(links, gn_storage_links(c->cfg.storage, links), link);

	return gn_auth_meet(c->cfg.auth, link->address, link->key) &&
	       gn_storage_set_links(c->cfg.storage, links, count);
}

static void on_result(void *console, enum gn_pairing_result result, const struct gn_pairing_link *link)
{
	struct gn_console *c = console;

	switch (result) {
	case GN_CODE_WANTED:
		step(c, GN_PAIR_CODE);
		break;
	case GN_PAIRED:
		if (remember(c, link)) {
			step(c, GN_PAIR_DONE);
			c->cfg.paired(c->cfg.ctx, link);
		} else {
			step(c, GN_PAIR_UNSTORED);
		}
		break;
	case GN_WRONG_CODE:
		step(c, GN_PAIR_WRONG);
		break;
	case GN_NO_ANSWER:
		step(c, GN_PAIR_SILENT);
		break;
	}
}

static void stop_pairing(struct gn_console *c)
{
	gn_terminal_stop(&c->terminal);
	c->step = GN_PAIR_IDLE;
	c->found.count = 0;
	done(c, GN_NEWS_PAIRING); /* nobody will ask about it */
}

void gn_console_pairing(struct gn_console *c, const uint8_t *frame, size_t len, int8_t strength, int64_t now)
{
	c->now = now;
	c->strength = strength;
	gn_terminal_receive(&c->terminal, frame, len, now);
}

/* -------------------------------- requests -------------------------------- */

static enum gn_wire_status hello(struct gn_console *c)
{
	/* Whoever was pairing is not there any more, or does not know. */
	stop_pairing(c);
	stop_keys(c);
	c->greeted = true;
	c->news = GN_NEWS_MAIL | GN_NEWS_OUTCOME | GN_NEWS_CONFLICT | GN_NEWS_STATUS;
	c->news_at = INT64_MIN;
	put8(c, GN_WIRE_VERSION);
	return GN_OK;
}

static enum gn_wire_status status(struct gn_console *c)
{
	struct gn_node *n = c->cfg.node;
	struct gn_pairing_link links[GN_MAX_LINKS];
	uint8_t mail = 0;

	for (size_t i = 0; i < GN_MAX_KEPT; i++) {
		mail = (uint8_t)(mail + (c->cfg.storage->kept[i].id != 0));
	}
	put(c, c->cfg.auth->address.b, GN_ADDR_SIZE);
	for (int i = 0; i < GN_INTERFACES; i++) {
		put8(c, (uint8_t)((n->attached >> i & 1) + (n->up >> i & 1)));
		put8(c, gn_router_neighbours(&n->router, (enum gn_interface)i, c->now));
	}
	put8(c, n->outbox_count);
	put8(c, mail);
	put8(c, (uint8_t)gn_storage_links(c->cfg.storage, links));
	done(c, GN_NEWS_STATUS);
	return GN_OK;
}

static enum gn_wire_status next(struct gn_console *c, uint32_t after)
{
	struct gn_kept_message msg;
	uint8_t text[GN_PAYLOAD_MAX];
	uint32_t age;

	if (!gn_inbox_next(c->cfg.inbox, after, &msg, text)) {
		done(c, GN_NEWS_MAIL);
		return GN_NONE;
	}
	age = gn_inbox_age(c->cfg.inbox, &msg);
	age = age < 0xFFFF ? age : 0xFFFF;
	put32(c, msg.id);
	put(c, msg.src.b, GN_ADDR_SIZE);
	put32(c, msg.seq);
	put8(c, msg.type);
	put8(c, (uint8_t)msg.trust);
	put8(c, msg.known);
	put8(c, (uint8_t)(age >> 8));
	put8(c, (uint8_t)age);
	put(c, text, msg.len);
	return GN_OK;
}

/* Did we take this message before, and could not say so because one of us was
 * switched off? The other side knows our numbers up to `after`, and a message
 * stays in the storage until it has been told what became of it. */
static uint32_t taken_before(struct gn_console *c, uint32_t after, const struct gn_message *msg, const uint8_t *text)
{
	for (size_t i = 0; i < GN_MAX_OUTBOX; i++) {
		struct gn_message m;
		uint8_t its_text[GN_PAYLOAD_MAX];

		if (c->cfg.storage->message[i].at && c->cfg.storage->message[i].seq > after &&
		    gn_storage_message(c->cfg.storage, i, &m, its_text) && same(m.dst, msg->dst) &&
		    m.type == msg->type && m.is_signed == msg->is_signed && m.len == msg->len &&
		    memcmp(its_text, text, m.len) == 0) {
			return m.seq;
		}
	}
	return 0;
}

static enum gn_wire_status send(struct gn_console *c, const uint8_t *p, size_t len)
{
	struct gn_message msg = {0};
	int error;

	if (len < 10) {
		return GN_BAD;
	}
	msg.dst = get_addr(p + 4);
	msg.type = p[8];
	msg.is_signed = p[9];
	msg.len = (uint8_t)(len - 10);
	if (same(msg.dst, nobody) || same(msg.dst, c->cfg.auth->address)) {
		return GN_BAD;
	}
	msg.seq = taken_before(c, get32(p), &msg, p + 10);
	if (!msg.seq) {
		if (c->cfg.node->outbox_count + c->outcomes >= GN_MAX_OUTBOX) {
			return GN_FULL;
		}
		error = gn_node_send(c->cfg.node, msg.dst, (enum gn_type)msg.type, p + 10, msg.len, msg.is_signed,
				     &msg.seq, c->now);
		switch (error) {
		case 0:
			break;
		case GN_ERR_TOO_LONG:
			return GN_TOO_LONG;
		case GN_ERR_OUTBOX_FULL:
			return GN_FULL;
		case GN_ERR_STORAGE:
			return GN_FAILED;
		default:
			return GN_BAD;
		}
	}
	put32(c, msg.seq);
	return GN_OK;
}

static enum gn_wire_status outcome(struct gn_console *c)
{
	if (!c->outcomes) {
		done(c, GN_NEWS_OUTCOME);
		return GN_NONE;
	}
	put32(c, c->outcome[0].seq);
	put8(c, c->outcome[0].acknowledged);
	return GN_OK;
}

static enum gn_wire_status told(struct gn_console *c, uint32_t seq)
{
	for (size_t i = 0; i < c->outcomes; i++) {
		if (c->outcome[i].seq == seq) {
			gn_storage_settled(c->cfg.storage, seq);
			c->outcomes--;
			memmove(&c->outcome[i], &c->outcome[i + 1], (c->outcomes - i) * sizeof(c->outcome[0]));
			break;
		}
	}
	return GN_OK;
}

static enum gn_wire_status peer(struct gn_console *c, struct gn_addr addr)
{
	const bool us = same(addr, c->cfg.auth->address);
	const uint8_t *key = us ? gn_auth_public_key(c->cfg.auth) : gn_auth_key(c->cfg.auth, addr);
	struct gn_path path;
	const bool reachable = !us && gn_router_path(&c->cfg.node->router, addr, c->now, &path);

	put8(c, reachable ? path.cost : 0);
	put8(c, reachable ? (uint8_t)path.iface : 0);
	put8(c, key && !us && gn_auth_is_acquaintance(c->cfg.auth, addr));
	put8(c, us ? c->impersonated : gn_auth_has_conflict(c->cfg.auth, addr));
	if (key) {
		put_fingerprint(c, addr, key);
	}
	return GN_OK;
}

static enum gn_wire_status conflict(struct gn_console *c, size_t index)
{
	struct gn_addr addr = c->cfg.auth->address;
	const uint8_t *known = gn_auth_public_key(c->cfg.auth), *offered = c->impostor;

	if (!(c->impersonated && index == 0) &&
	    !gn_auth_conflict(c->cfg.auth, index - c->impersonated, &addr, &known, &offered)) {
		done(c, GN_NEWS_CONFLICT);
		return GN_NONE;
	}
	put(c, addr.b, GN_ADDR_SIZE);
	put_fingerprint(c, addr, known);
	put_fingerprint(c, addr, offered);
	put(c, offered, GN_KEY_SIZE);
	return GN_OK;
}

static enum gn_wire_status accept(struct gn_console *c, const uint8_t *p)
{
	return gn_auth_accept(c->cfg.auth, get_addr(p), p + GN_ADDR_SIZE) ? GN_OK : GN_NONE;
}

static enum gn_wire_status set_address(struct gn_console *c, struct gn_addr addr)
{
	struct gn_addr old;
	uint8_t seed[GN_SEED_SIZE];
	bool good;

	if (same(addr, nobody) || same(addr, everyone)) {
		return GN_BAD;
	}
	good = gn_storage_identity(c->cfg.storage, &old, seed);
	if (good && !same(addr, old)) {
		good = gn_storage_introduce_again(c->cfg.storage) &&
		       gn_storage_set_identity(c->cfg.storage, addr, seed);
	}
	crypto_wipe(seed, sizeof(seed));
	if (good && !same(addr, c->cfg.auth->address)) {
		c->cfg.restart(c->cfg.ctx);
	}
	return good ? GN_OK : GN_FAILED;
}

static void choose(struct gn_console *c, const uint8_t *id, bool take_over)
{
	struct gn_pairing_link links[GN_MAX_LINKS];
	const size_t count = gn_storage_links(c->cfg.storage, links);
	const uint8_t number = gn_pairing_free_number(c->terminal.address, links, count);

	crypto_wipe(links, sizeof(links));
	gn_terminal_choose(&c->terminal, id, take_over, number, c->now);
}

static enum gn_wire_status enter(struct gn_console *c, const uint8_t *p)
{
	char code[GN_PAIRING_CODE_LENGTH + 1] = {0};

	memcpy(code, p, GN_PAIRING_CODE_LENGTH);
	if (!gn_terminal_enter(&c->terminal, code, c->now)) {
		return GN_BAD;
	}
	step(c, GN_PAIR_CHECKING);
	return GN_OK;
}

static enum gn_wire_status pairing_state(struct gn_console *c)
{
	put8(c, c->step);
	put_found(c, &c->found);
	done(c, GN_NEWS_PAIRING);
	return GN_OK;
}

static enum gn_wire_status keys(struct gn_console *c, uint8_t kind, const uint8_t *p, size_t len)
{
	struct gn_wireless *w = c->cfg.wireless;

	if (len != (kind == GN_KEYS_CHOOSE ? GN_FOUND_ID : 0)) {
		return GN_BAD;
	}
	c->keys_watched = kind != GN_KEYS_STOP;
	switch (kind) {
	case GN_KEYS_SEEK:
		gn_wireless_seek(w, c->now);
		return GN_OK;
	case GN_KEYS_CHOOSE:
		return gn_wireless_choose(w, p, c->now) ? GN_OK : GN_BAD;
	case GN_KEYS_STOP:
		stop_keys(c);
		return GN_OK;
	case GN_KEYS_FORGET:
		gn_wireless_forget(w);
		return GN_OK;
	default:
		put8(c, (uint8_t)gn_wireless_state(w));
		put32(c, w->step == GN_KEYS_CODE ? w->code : 0);
		put_found(c, &w->found);
		done(c, GN_NEWS_KEYS);
		return GN_OK;
	}
}

static enum gn_wire_status answer(struct gn_console *c, uint8_t kind, const uint8_t *p, size_t len)
{
	if (kind == GN_HELLO) {
		return hello(c); /* of any version, so that they can tell */
	}
	if (!c->greeted) {
		return GN_WHO;
	}
	if (same(c->cfg.auth->address, nobody) && kind != GN_STATUS && kind != GN_SET_ADDRESS) {
		return GN_NO_ADDRESS;
	}
	switch (kind) {
	case GN_STATUS:
		return len == 0 ? status(c) : GN_BAD;
	case GN_NEXT:
		return len == 4 ? next(c, get32(p)) : GN_BAD;
	case GN_REMOVE:
		if (len != 4) {
			return GN_BAD;
		}
		gn_inbox_remove(c->cfg.inbox, get32(p));
		return GN_OK;
	case GN_SEND:
		return send(c, p, len);
	case GN_CALL_ALL:
		return gn_node_broadcast(c->cfg.node, p, len, c->now) == 0 ? GN_OK : GN_TOO_LONG;
	case GN_OUTCOME:
		return len == 0 ? outcome(c) : GN_BAD;
	case GN_TOLD:
		return len == 4 ? told(c, get32(p)) : GN_BAD;
	case GN_PEER:
		return len == GN_ADDR_SIZE ? peer(c, get_addr(p)) : GN_BAD;
	case GN_CONFLICT:
		return len == 1 ? conflict(c, p[0]) : GN_BAD;
	case GN_ACCEPT:
		return len == GN_ADDR_SIZE + GN_KEY_SIZE ? accept(c, p) : GN_BAD;
	case GN_SET_ADDRESS:
		return len == GN_ADDR_SIZE ? set_address(c, get_addr(p)) : GN_BAD;
	case GN_PAIR_SEEK:
		if (len != 0) {
			return GN_BAD;
		}
		stop_pairing(c);
		step(c, GN_PAIR_SEEKING);
		gn_terminal_seek(&c->terminal, c->now);
		return GN_OK;
	case GN_PAIR_CHOOSE:
		if (len != GN_PAIRING_ID_SIZE + 1) {
			return GN_BAD;
		}
		step(c, GN_PAIR_ASKING);
		choose(c, p, p[GN_PAIRING_ID_SIZE]);
		return GN_OK;
	case GN_PAIR_ENTER:
		return len == GN_PAIRING_CODE_LENGTH ? enter(c, p) : GN_BAD;
	case GN_PAIR_STOP:
		stop_pairing(c);
		return len == 0 ? GN_OK : GN_BAD;
	case GN_PAIR_STATE:
		return len == 0 ? pairing_state(c) : GN_BAD;
	case GN_KEYS_SEEK:
	case GN_KEYS_CHOOSE:
	case GN_KEYS_STOP:
	case GN_KEYS_FORGET:
	case GN_KEYS_STATE:
		return keys(c, kind, p, len);
	default:
		return GN_BAD;
	}
}

static void receive(struct gn_console *c, const uint8_t *frame, size_t len)
{
	const uint8_t kind = frame[0], number = frame[1];

	if (kind & GN_ANSWER) {
		return; /* an echo */
	}
	/* The same one again: they did not get our answer. A greeting is always
	 * new, because whoever greets has forgotten what they asked before. */
	if (kind == GN_HELLO || !c->last || number != c->last || kind != c->last_kind) {
		c->answer_len = 0;
		put8(c, kind | GN_ANSWER);
		put8(c, number);
		put8(c, 0);
		c->answer[2] = (uint8_t)answer(c, kind, frame + 2, len - 2);
		c->last = kind == GN_HELLO || c->answer[2] == GN_WHO ? 0 : number;
		c->last_kind = kind;
	}
	gn_wire_send(c->answer, c->answer_len, c->cfg.write, c->cfg.ctx);
}

/* ---------------------------------- rest ---------------------------------- */

static void on_send(void *console, const uint8_t *frame, size_t len)
{
	struct gn_console *c = console;

	c->cfg.send_pairing(c->cfg.ctx, frame, len);
}

static void on_random(void *console, uint8_t *out, size_t len)
{
	struct gn_console *c = console;

	c->cfg.random(c->cfg.ctx, out, len);
}

void gn_console_init(struct gn_console *c, const struct gn_console_config *cfg, int64_t now)
{
	const struct gn_terminal_callbacks cb = {c, on_send, on_random, on_found, on_result};

	memset(c, 0, sizeof(*c));
	c->cfg = *cfg;
	c->now = now;
	gn_terminal_init(&c->terminal, cfg->auth->address, gn_auth_public_key(cfg->auth), &cb);
	tell(c, GN_NEWS_RESTARTED);
}

void gn_console_push(struct gn_console *c, uint8_t byte, int64_t now)
{
	const size_t len = gn_line_push(&c->line, byte);

	c->now = now;
	if (len) {
		receive(c, c->line.buf, len);
	}
}

void gn_console_run(struct gn_console *c, int64_t now)
{
	c->now = now;
	gn_terminal_run(&c->terminal, now);
	if (c->news && now >= c->news_at) {
		/* Before the greeting, nothing else would be understood. */
		uint8_t frame[3 + 2] = {GN_NEWS, 0, c->greeted ? c->news : GN_NEWS_RESTARTED};

		gn_wire_send(frame, 3, c->cfg.write, c->cfg.ctx);
		c->news_at = now + NEWS_INTERVAL;
	}
}

int64_t gn_console_next(const struct gn_console *c)
{
	const int64_t at = gn_terminal_next(&c->terminal);

	return c->news && c->news_at < at ? c->news_at : at;
}

void gn_console_fingerprint(struct gn_addr addr, const uint8_t key[GN_KEY_SIZE], uint8_t out[GN_FINGERPRINT_SIZE])
{
	static const uint8_t label[] = "gridnet fingerprint v1";
	crypto_sha512_ctx sha;
	uint8_t hash[64];

	crypto_sha512_init(&sha);
	crypto_sha512_update(&sha, label, sizeof(label) - 1);
	crypto_sha512_update(&sha, addr.b, GN_ADDR_SIZE);
	crypto_sha512_update(&sha, key, GN_KEY_SIZE);
	crypto_sha512_final(&sha, hash);
	for (size_t i = 0; i < GN_FINGERPRINT_SIZE; i += 2) {
		const unsigned group = ((unsigned)hash[i] << 8 | hash[i + 1]) % 10000u;

		out[i] = (uint8_t)(group >> 8);
		out[i + 1] = (uint8_t)group;
	}
}
