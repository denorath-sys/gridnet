/* SPDX-License-Identifier: GPL-3.0-only */
#include "unit.h"

#include <string.h>

#include "monocypher.h"

/* ms */
#define HOUR (3600 * 1000)
/* A Terminal says that it is here, so that the others know it before it has to call for help
 * (docs/threat-model.md D9). */
#define SHOW_FIRST 60000
#define SHOW_AGAIN (3 * HOUR)
#define SHOW_SPREAD 600000 /* not all at once when the power comes back */
#define SHOW_SELDOM 4	   /* without an Adapter only one in so many: it wakes up all neighbours, and they live on batteries */
#define LIGHT_STEP 50
#define PLC_COST 4 /* docs/channels.md C4 */
#define MAINS_GONE 100	 /* a shorter gap does not matter */
#define MAINS_BACK 2000
#define FAREWELL 300
#define FAREWELLS 5
#define PAIRING_TIME 30000 /* after the last word of the main processor about it */

#define U ((struct gn_unit *)ctx)

/* --------------------------------- the node ------------------------------- */

static void on_transmit(void *ctx, enum gn_interface iface, const uint8_t *data, size_t len, struct gn_claim claim)
{
	struct gn_unit *u = U;

	if (iface == GN_PLC) {
		gn_air_add(&u->is.adapter.waiting, data, len, claim);
	} else if (iface == GN_MESH) {
		gn_air_add(&u->mesh, data, len, claim); /* or it is lost, as on the air */
	} else if (iface == GN_LINK && u->role == GN_TERMINAL) {
		u->host.link_send(u->host.ctx, NULL, data, len - GN_CRC_SIZE);
	} else if (iface == GN_LINK) {
		for (size_t i = 0; i < u->is.adapter.stations.count; i++) {
			u->host.link_send(u->host.ctx, u->is.adapter.stations.station[i].mac, data, len - GN_CRC_SIZE);
		}
	}
}

/* ESP-NOW sends at 1 Mbit/s: 192 us of preamble and 43 bytes around ours. The link is much
 * faster, but it is only the two of us there, so that is close enough. */
static uint32_t on_airtime(void *ctx, enum gn_interface iface, size_t len)
{
	(void)ctx;
	if (iface == GN_PLC) {
		return gn_plc_airtime(len);
	}
	return iface == GN_LINK ? 200 : 192 + 8 * ((uint32_t)len - GN_CRC_SIZE + 43);
}

static uint32_t on_random(void *ctx, uint32_t max)
{
	uint32_t mask = max, v;

	for (unsigned i = 1; i < 32; i *= 2) {
		mask |= mask >> i;
	}
	do {
		U->host.random(U->host.ctx, (uint8_t *)&v, sizeof(v));
		v &= mask;
	} while (v > max);
	return v;
}

static enum gn_trust on_judge(void *ctx, const struct gn_packet *p) { return gn_auth_judge(&U->auth, p); }
static bool on_impersonates(void *ctx, const struct gn_packet *p) { return gn_auth_impersonates_us(&U->auth, p); }
static bool on_has_conflict(void *ctx, struct gn_addr a) { return gn_auth_has_conflict(&U->auth, a); }
static enum gn_freshness on_freshness(void *ctx, const struct gn_packet *p) { return gn_auth_freshness(&U->auth, p); }
static enum gn_freshness on_message_freshness(void *ctx, const struct gn_packet *p)
{
	return gn_auth_message_freshness(&U->auth, p);
}
static void on_message_kept(void *ctx, const struct gn_packet *p) { gn_auth_message_kept(&U->auth, p); }
static bool on_knows_key(void *ctx, struct gn_addr a) { return gn_auth_knows_key(&U->auth, a); }
static bool on_is_acquaintance(void *ctx, struct gn_addr a) { return gn_auth_is_acquaintance(&U->auth, a); }
static void on_sign(void *ctx, const struct gn_packet *p, uint8_t *s) { gn_auth_sign(&U->auth, p, s); }
static bool on_seal(void *ctx, const struct gn_packet *p, bool s, uint8_t *o) { return gn_auth_seal(&U->auth, p, s, o); }
static bool on_open(void *ctx, const struct gn_packet *p, uint8_t *o) { return gn_auth_open(&U->auth, p, o); }
static bool on_store(void *ctx, const struct gn_message *m, const uint8_t *t) { return gn_storage_store(&U->storage, m, t); }
static bool on_load(void *ctx, uint32_t seq, uint8_t *t) { return gn_storage_load(&U->storage, seq, t); }
static void on_store_age(void *ctx, uint32_t seq, uint32_t age) { gn_storage_store_age(&U->storage, seq, age); }
static bool on_store_seq(void *ctx, uint32_t seq) { return gn_storage_store_seq(&U->storage, seq); }
static void on_store_introduced(void *ctx) { gn_storage_store_introduced(&U->storage); }

/* Nobody reads what is sent to an Adapter. So it does not acknowledge it either, and the sender
 * learns that it was not delivered. */
static bool on_deliver(void *ctx, const struct gn_packet *p, enum gn_trust trust)
{
	return U->role == GN_TERMINAL && gn_inbox_deliver(&U->is.terminal.inbox, p, trust);
}

static void on_settled(void *ctx, uint32_t seq, bool acknowledged)
{
	if (U->role == GN_TERMINAL) {
		gn_console_settled(&U->is.terminal.console, seq, acknowledged);
	} else {
		gn_storage_settled(&U->storage, seq);
	}
}

static void on_store_peer(void *ctx, uint8_t slot, const struct gn_peer_record *r)
{
	gn_storage_store_peer(&U->storage, slot, r);
}
static void on_store_delivered(void *ctx, uint8_t slot, uint32_t seq)
{
	gn_storage_store_delivered(&U->storage, slot, seq);
}
static void on_store_week(void *ctx, uint8_t hours) { gn_storage_store_week(&U->storage, hours); }

/* An Adapter has nobody to ask, and goes on believing the first key. */
static void on_conflict(void *ctx, struct gn_addr a, const uint8_t *known, const uint8_t *offered)
{
	if (U->role == GN_TERMINAL) {
		gn_console_conflict(&U->is.terminal.console, a, known, offered);
	}
}

/* ------------------------------- the Terminal ----------------------------- */

static void on_write(void *ctx, const uint8_t *data, size_t len) { U->host.write(U->host.ctx, data, len); }
static void on_random_bytes(void *ctx, uint8_t *out, size_t len) { U->host.random(U->host.ctx, out, len); }
static void on_restart(void *ctx) { U->host.restart(U->host.ctx); }
static void on_paired(void *ctx, const struct gn_pairing_link *link)
{
	gn_tether_paired(&U->is.terminal.tether, link->address, U->now);
}
/* These do not wait for the packets in line: they are few, and a node that has no address has no
 * others. */
static void on_send_pairing(void *ctx, const uint8_t *frame, size_t len) { U->host.mesh_send(U->host.ctx, frame, len); }

static void on_scan(void *ctx) { U->host.scan(U->host.ctx); }
static void on_join(void *ctx, const char *name, const char *passphrase) { U->host.join(U->host.ctx, name, passphrase); }
static void on_leave(void *ctx) { U->host.leave(U->host.ctx); }
static void on_send_link(void *ctx, const uint8_t *data, size_t len) { U->host.link_send(U->host.ctx, NULL, data, len); }
static size_t on_links(void *ctx, struct gn_pairing_link links[GN_MAX_LINKS]) { return gn_storage_links(&U->storage, links); }

static void on_keys_seek(void *ctx) { U->host.keys_seek(U->host.ctx); }
static void on_keys_choose(void *ctx, const uint8_t *id) { U->host.keys_choose(U->host.ctx, id); }
static void on_keys_stop(void *ctx) { U->host.keys_stop(U->host.ctx); }
static void on_keys_forget(void *ctx) { U->host.keys_forget(U->host.ctx); }
static void on_key(void *ctx, uint32_t key, bool repeated) { gn_console_key(&U->is.terminal.console, key, repeated); }
static void on_keys_changed(void *ctx) { gn_console_keys_changed(&U->is.terminal.console); }

/* -------------------------------- the Adapter ----------------------------- */

static bool on_keep(void *ctx, const struct gn_pairing_link *own, struct gn_addr terminal, const uint8_t key[GN_KEY_SIZE])
{
	struct gn_unit *u = U;
	struct gn_pairing_link links[GN_MAX_LINKS];
	struct gn_addr old;
	uint8_t seed[GN_SEED_SIZE];
	bool good = gn_storage_identity(&u->storage, &old, seed);

	if (good && memcmp(old.b, own->address.b, GN_ADDR_SIZE) != 0) {
		good = gn_storage_introduce_again(&u->storage) && gn_storage_set_identity(&u->storage, own->address, seed);
	}
	crypto_wipe(seed, sizeof(seed));
	good = good && gn_auth_meet(&u->auth, terminal, key);
	/* One more Terminal changes nothing for those that are there already. */
	if (good && (!gn_storage_links(&u->storage, links) || memcmp(&links[0], own, sizeof(*own)) != 0)) {
		/* Last, because without a link the node does not run. */
		good = gn_storage_set_links(&u->storage, own, 1);
		u->must_renew = u->must_renew || good;
	}
	crypto_wipe(links, sizeof(links));
	return good;
}

static void on_modem_reset(void *ctx, bool on) { U->host.modem_reset(U->host.ctx, on); }
static void on_modem_request(void *ctx, bool on) { U->host.modem_request(U->host.ctx, on); }
static void on_modem_write(void *ctx, const uint8_t *data, size_t len, bool command)
{
	U->host.modem_write(U->host.ctx, data, len, command);
}

static size_t on_take(void *ctx, uint8_t out[GN_PLC_MAX])
{
	struct gn_unit *u = U;
	size_t len;
	const uint8_t *frame = gn_air_peek(&u->is.adapter.waiting, &u->node, GN_PLC, u->now, &len);

	u->is.adapter.offered = frame != NULL;
	return frame ? gn_air_unwrap(frame, len, out) : 0;
}

static void on_done(void *ctx, bool finished)
{
	struct gn_unit *u = U;

	if (finished && u->is.adapter.offered) {
		gn_air_drop(&u->is.adapter.waiting);
	}
	u->is.adapter.offered = false;
}

static void on_heard(void *ctx, const uint8_t *data, size_t len)
{
	struct gn_unit *u = U;

	if (u->running) {
		memcpy(u->packet, data, len); /* at most GN_PLC_MAX, as a packet */
		gn_node_receive(&u->node, GN_PLC, u->packet, len, u->now);
	}
}

static void begin_modem(struct gn_unit *u)
{
	const struct gn_plc_host modem = {u, on_modem_reset, on_modem_request, on_modem_write, on_take, on_done, on_heard,
					  on_random};

	gn_plc_init(&u->is.adapter.plc, &modem, u->now);
}

/* ---------------------------------- both ---------------------------------- */

#undef U

/* Everything that depends on our address, from what is stored. */
static bool start(struct gn_unit *u)
{
	const struct gn_auth_callbacks auth = {u, on_store_peer, on_store_delivered, on_store_week, on_conflict};
	struct gn_node_config cfg;
	struct gn_pairing_link links[GN_MAX_LINKS];
	uint8_t seed[GN_SEED_SIZE];
	const struct gn_addr nobody = {{0}};

	memset(&cfg, 0, sizeof(cfg));
	if (!gn_storage_identity(&u->storage, &cfg.address, seed)) {
		cfg.address = nobody;
		u->host.random(u->host.ctx, seed, sizeof(seed));
		if (!gn_storage_set_identity(&u->storage, cfg.address, seed)) {
			return false;
		}
	}
	gn_auth_init(&u->auth, cfg.address, seed, &auth);
	crypto_wipe(seed, sizeof(seed));
	gn_storage_load_auth(&u->storage, &u->auth);
	memcpy(cfg.public_key, gn_auth_public_key(&u->auth), GN_KEY_SIZE);
	u->host.random(u->host.ctx, cfg.hash_key, sizeof(cfg.hash_key));
	gn_storage_load_config(&u->storage, &cfg);
	cfg.cb = (struct gn_node_callbacks){
		.ctx = u, .transmit = on_transmit, .airtime = on_airtime, .random = on_random, .judge = on_judge,
		.impersonates_us = on_impersonates, .has_conflict = on_has_conflict, .freshness = on_freshness,
		.message_freshness = on_message_freshness, .message_kept = on_message_kept,
		.knows_key = on_knows_key, .is_acquaintance = on_is_acquaintance, .sign = on_sign, .seal = on_seal,
		.open = on_open, .store = on_store, .load = on_load, .store_age = on_store_age,
		.store_seq = on_store_seq, .store_introduced = on_store_introduced, .deliver = on_deliver,
		.settled = on_settled,
	};
	gn_air_clear(&u->mesh);
	gn_rhythm_switch(&u->rhythm, false, u->now);
	if (u->role == GN_ADAPTER) {
		gn_air_clear(&u->is.adapter.waiting);
		u->is.adapter.offered = false;
		u->is.adapter.on_line = false;
	}
	gn_node_init(&u->node, &cfg, u->now);
	u->linked = false;
	u->running = memcmp(cfg.address.b, nobody.b, GN_ADDR_SIZE) != 0 &&
		     (u->role == GN_TERMINAL || gn_storage_links(&u->storage, links) > 0);
	return true;
}

/* What needs the console to be there. */
static void run_node(struct gn_unit *u)
{
	if (!u->running) {
		return;
	}
	gn_node_attach(&u->node, GN_MESH, 1, u->now);
	gn_node_attach(&u->node, GN_LINK, 1, u->now);
	gn_node_switch(&u->node, GN_LINK, false, u->now);
	if (u->role == GN_ADAPTER) {
		gn_node_attach(&u->node, GN_PLC, PLC_COST, u->now);
		gn_node_switch(&u->node, GN_PLC, false, u->now); /* until the modem works */
	}
	gn_storage_resume(&u->storage, &u->node, u->now);
}

static void serve(struct gn_unit *u)
{
	struct gn_pairing_link links[GN_MAX_LINKS];
	char name[17], passphrase[33];

	if (gn_storage_links(&u->storage, links)) {
		gn_pairing_wifi(&links[0], name, passphrase);
		u->host.serve(u->host.ctx, name, passphrase);
		crypto_wipe(passphrase, sizeof(passphrase));
	}
	crypto_wipe(links, sizeof(links));
}

bool gn_unit_init(struct gn_unit *u, enum gn_role role, bool powered, const struct gn_unit_host *host, int64_t now)
{
	memset(u, 0, sizeof(*u));
	u->host = *host;
	u->role = role;
	u->now = now;
	u->hour_at = now + HOUR;
	u->shows = 0;
	u->show_at = now + SHOW_FIRST + on_random(u, SHOW_SPREAD);
	gn_rhythm_init(&u->rhythm, on_random, u, now);
	if (!gn_storage_mount(&u->storage, &host->flash) || !start(u)) {
		return false;
	}
	if (role == GN_TERMINAL) {
		const struct gn_console_config console = {
			&u->node, &u->auth, &u->storage, &u->is.terminal.inbox, &u->is.terminal.wireless, u, on_write, on_send_pairing,
			on_random_bytes, on_paired, on_restart};
		const struct gn_link_host link = {u, on_scan, on_join, on_leave, on_send_link, on_links};
		const struct gn_wireless_host wireless = {u, on_keys_seek, on_keys_choose, on_keys_stop, on_keys_forget,
							  on_key, on_keys_changed};
		struct gn_inbox *in = &u->is.terminal.inbox;

		in->storage = &u->storage;
		in->auth = &u->auth;
		in->arrived = gn_console_arrived;
		in->ctx = &u->is.terminal.console;
		gn_inbox_resume(in);
		gn_console_init(&u->is.terminal.console, &console, now);
		gn_wireless_init(&u->is.terminal.wireless, &wireless);
		gn_tether_init(&u->is.terminal.tether, &link, now);
		u->is.terminal.listening = true;
		u->is.terminal.listen_until = now;
		u->host.listen(u->host.ctx, true);
	} else {
		const struct gn_adapter_callbacks pairing = {u, on_send_pairing, on_random_bytes, on_keep};
		struct gn_pairing_link links[GN_MAX_LINKS];
		const bool owned = gn_storage_links(&u->storage, links) > 0;

		begin_modem(u);
		gn_adapter_init(&u->is.adapter.pairing, gn_auth_public_key(&u->auth), owned ? &links[0] : NULL,
				&pairing, now);
		crypto_wipe(links, sizeof(links));
		u->is.adapter.open = powered || !owned;
		u->is.adapter.light_at = now;
		u->is.adapter.silent_at = GN_NEVER;
		u->is.adapter.supply_at = now;
		u->host.light(u->host.ctx, false);
		serve(u);
	}
	run_node(u);
	return true;
}

/* The Terminal's mesh is on when the link is not. */
static void switch_link(struct gn_unit *u, bool up)
{
	if (u->linked == up) {
		return;
	}
	u->linked = up;
	if (u->running) {
		if (u->role == GN_TERMINAL) {
			if (up) {
				gn_air_clear(&u->mesh);
				gn_node_leave(&u->node, GN_MESH, u->now); /* the goodbye goes out nevertheless */
			} else {
				gn_node_switch(&u->node, GN_MESH, true, u->now);
			}
		}
		gn_node_switch(&u->node, GN_LINK, up, u->now);
	}
	if (u->role == GN_TERMINAL) {
		gn_console_changed(&u->is.terminal.console);
	}
}

/* Says the time if it is due, and finds out whether to listen. */
static void run_rhythm(struct gn_unit *u)
{
	uint8_t frame[GN_CLOCK_SIZE];

	gn_rhythm_switch(&u->rhythm, u->running && (u->role == GN_TERMINAL ? !u->linked : u->is.adapter.supply != GN_ON_CAPACITOR),
			 u->now);
	if (gn_rhythm_run(&u->rhythm, gn_air_demand(&u->mesh), frame, u->now)) {
		gn_air_taken(&u->mesh, u->now);
		u->host.mesh_send(u->host.ctx, frame, sizeof(frame));
	}
}

static void run_terminal(struct gn_unit *u)
{
	const uint8_t step = u->is.terminal.console.step;
	bool listen;

	gn_wireless_run(&u->is.terminal.wireless, u->now);
	gn_console_run(&u->is.terminal.console, u->now);
	gn_tether_run(&u->is.terminal.tether, u->now);
	switch_link(u, u->is.terminal.tether.up);
	run_rhythm(u);
	if (step == GN_PAIR_SEEKING || step == GN_PAIR_ASKING || step == GN_PAIR_CODE || step == GN_PAIR_CHECKING) {
		u->is.terminal.listen_until = u->now + PAIRING_TIME;
	}
	listen = u->rhythm.awake || u->now < u->is.terminal.listen_until;
	if (listen != u->is.terminal.listening) {
		u->is.terminal.listening = listen;
		u->host.listen(u->host.ctx, listen);
	}
}

/* Mains has gone, and soon we will, too. The Terminals of this home turn to the mesh at once, and
 * whoever has a route through us forgets it. The powerline is dead, and its modem would empty the
 * capacitor. */
static void leave(struct gn_unit *u)
{
	u->is.adapter.farewells = FAREWELLS;
	u->is.adapter.farewell_at = u->now;
	switch_link(u, false);
	gn_air_clear(&u->is.adapter.waiting);
	u->is.adapter.offered = false;
	u->is.adapter.on_line = false;
	u->host.modem_request(u->host.ctx, false);
	u->host.modem_reset(u->host.ctx, true);
	if (u->running) {
		gn_node_switch(&u->node, GN_PLC, false, u->now);
		gn_air_clear(&u->mesh);
		gn_node_leave(&u->node, GN_MESH, u->now); /* the goodbye goes out nevertheless */
	}
}

/* It was short enough for the capacitor. */
static void come_back(struct gn_unit *u)
{
	u->is.adapter.stations.count = 0;
	begin_modem(u);
	if (u->running) {
		gn_node_switch(&u->node, GN_MESH, true, u->now);
	}
}

static void look_at_mains(struct gn_unit *u)
{
	const bool on = u->host.mains(u->host.ctx);

	if (on == (u->is.adapter.supply == GN_ON_MAINS)) {
		u->is.adapter.supply_at = u->now;
	} else if (u->now - u->is.adapter.supply_at >= (on ? MAINS_BACK : MAINS_GONE)) {
		if (!on) {
			leave(u);
		} else if (u->is.adapter.supply == GN_ON_CAPACITOR) {
			come_back(u);
		}
		u->is.adapter.supply = on ? GN_ON_MAINS : GN_ON_CAPACITOR;
		u->is.adapter.supply_at = u->now;
	}
}

static void say_farewell(struct gn_unit *u)
{
	if (!u->is.adapter.farewells || u->now < u->is.adapter.farewell_at) {
		return;
	}
	for (size_t i = 0; i < u->is.adapter.stations.count; i++) {
		u->host.link_send(u->host.ctx, u->is.adapter.stations.station[i].mac, gn_farewell, GN_HELLO_SIZE);
	}
	u->is.adapter.farewells--;
	u->is.adapter.farewell_at = u->now + FAREWELL;
}

static void show_light(struct gn_unit *u, bool lit)
{
	if (lit != u->is.adapter.lit) {
		u->is.adapter.lit = lit;
		u->host.light(u->host.ctx, lit);
	}
}

static void run_adapter(struct gn_unit *u)
{
	look_at_mains(u);
	run_rhythm(u);
	if (u->is.adapter.supply == GN_ON_CAPACITOR) {
		say_farewell(u);
		show_light(u, false);
		u->is.adapter.light_at = u->now + LIGHT_STEP;
		u->is.adapter.silent_at = GN_NEVER;
		return;
	}
	if (u->must_renew) {
		u->must_renew = false;
		u->is.adapter.stations.count = 0;
		if (start(u)) {
			run_node(u);
		}
		serve(u);
	}
	u->is.adapter.silent_at = gn_stations_run(&u->is.adapter.stations, u->now);
	switch_link(u, u->is.adapter.stations.count > 0);
	if (u->running && gn_plc_up(&u->is.adapter.plc, u->now) != u->is.adapter.on_line) {
		u->is.adapter.on_line = !u->is.adapter.on_line;
		gn_node_switch(&u->node, GN_PLC, u->is.adapter.on_line, u->now);
		gn_air_clear(&u->is.adapter.waiting);
		u->is.adapter.offered = false;
	}
	if (u->now >= u->is.adapter.light_at) {
		const enum gn_light light = gn_adapter_light(&u->is.adapter.pairing, u->now);
		const bool lit = light == GN_LIGHT_FREE ? u->linked : light == GN_LIGHT_ON;

		u->is.adapter.light_at = u->now + LIGHT_STEP;
		show_light(u, lit);
	}
}

void gn_unit_run(struct gn_unit *u, int64_t now)
{
	const uint8_t *frame;
	size_t len;

	u->now = now;
	if (now >= u->hour_at) {
		u->hour_at += HOUR;
		gn_auth_tick(&u->auth);
	}
	if (u->role == GN_TERMINAL) {
		run_terminal(u);
	} else {
		run_adapter(u);
	}
	if (u->running) {
		if (u->role == GN_TERMINAL && now >= u->show_at) {
			u->show_at = now + SHOW_AGAIN + on_random(u, SHOW_SPREAD);
			if (u->shows++ % SHOW_SELDOM == 0 || u->linked) {
				gn_node_broadcast(&u->node, NULL, 0, now);
			}
		}
		gn_node_run(&u->node, now);
		frame = gn_rhythm_may_send(&u->rhythm, now) ? gn_air_next(&u->mesh, &u->node, GN_MESH, now, &len) : NULL;
		if (frame) {
			gn_rhythm_sent(&u->rhythm, now);
			u->host.mesh_send(u->host.ctx, frame, len);
		}
	}
	if (u->role == GN_ADAPTER && u->is.adapter.supply != GN_ON_CAPACITOR) {
		gn_plc_run(&u->is.adapter.plc, u->is.adapter.waiting.count > 0, now);
	}
}

static int64_t earlier(int64_t a, int64_t b)
{
	return a < b ? a : b;
}

int64_t gn_unit_next(const struct gn_unit *u)
{
	int64_t at = u->hour_at;

	if (u->running) {
		const int64_t due = gn_air_due(&u->mesh);
		const enum gn_demand waiting = due <= u->now ? gn_air_demand(&u->mesh) : GN_NO_DEMAND;
		const int64_t window = gn_rhythm_next(&u->rhythm, waiting);

		at = earlier(at, earlier(gn_node_next(&u->node), window));
		if (due > u->now) {
			at = earlier(at, due);
		}
	}
	if (u->role == GN_TERMINAL) {
		at = u->running ? earlier(at, u->show_at) : at;
		at = earlier(at, gn_console_next(&u->is.terminal.console));
		at = earlier(at, gn_wireless_next(&u->is.terminal.wireless));
		at = earlier(at, gn_tether_next(&u->is.terminal.tether));
		if (u->is.terminal.listening && u->is.terminal.listen_until > u->now) {
			at = earlier(at, u->is.terminal.listen_until);
		}
	} else {
		at = earlier(at, earlier(u->is.adapter.light_at, u->is.adapter.silent_at));
		if (u->is.adapter.supply != GN_ON_CAPACITOR) {
			at = earlier(at, gn_plc_next(&u->is.adapter.plc, u->is.adapter.waiting.count > 0));
		}
	}
	return at;
}

/* `data` without its CRC. */
static void receive(struct gn_unit *u, enum gn_interface iface, const uint8_t *data, size_t len)
{
	const size_t size = gn_air_unwrap(data, len, u->packet);

	if (!size) {
		u->refused++;
	} else if (u->running) {
		gn_node_receive(&u->node, iface, u->packet, size, u->now);
	}
}

void gn_unit_mesh(struct gn_unit *u, const uint8_t *data, size_t len, int8_t strength, int64_t now)
{
	u->now = now;
	u->received++;
	if (gn_rhythm_hear(&u->rhythm, data, len, now)) {
		return;
	}
	if (len < 4 || memcmp(data, GN_PAIRING_MAGIC, 4) != 0) {
		gn_rhythm_stray(&u->rhythm, now);
		receive(u, GN_MESH, data, len);
	} else if (u->role == GN_TERMINAL) {
		gn_console_pairing(&u->is.terminal.console, data, len, strength, now);
	} else if (u->is.adapter.open) {
		gn_adapter_receive(&u->is.adapter.pairing, data, len, now);
	}
}

void gn_unit_sent(struct gn_unit *u, int64_t now)
{
	u->now = now;
	gn_air_sent(&u->mesh);
}

void gn_unit_link(struct gn_unit *u, const uint8_t mac[GN_MAC_SIZE], const uint8_t *data, size_t len, int64_t now)
{
	const bool hello = len == GN_HELLO_SIZE && !memcmp(data, gn_hello, GN_HELLO_SIZE);

	u->now = now;
	if (u->role == GN_TERMINAL && len == GN_HELLO_SIZE && !memcmp(data, gn_farewell, GN_HELLO_SIZE)) {
		gn_tether_farewell(&u->is.terminal.tether, now);
		return;
	}
	if (u->role == GN_ADAPTER && u->is.adapter.supply == GN_ON_CAPACITOR) {
		u->host.link_send(u->host.ctx, mac, gn_farewell, GN_HELLO_SIZE); /* it has missed it, or has just come */
		return;
	}
	if (u->role == GN_TERMINAL) {
		gn_tether_heard(&u->is.terminal.tether, now);
	} else if (u->running) {
		gn_stations_heard(&u->is.adapter.stations, mac, now);
		if (hello) {
			u->host.link_send(u->host.ctx, mac, gn_hello, GN_HELLO_SIZE);
		} else {
			/* Terminals that share an Adapter do not hear each other. But to the router all who
			 * are on one interface do, so it would never pass anything on between them. */
			for (size_t i = 0; i < u->is.adapter.stations.count; i++) {
				if (memcmp(u->is.adapter.stations.station[i].mac, mac, GN_MAC_SIZE) != 0) {
					u->host.link_send(u->host.ctx, u->is.adapter.stations.station[i].mac, data, len);
				}
			}
		}
		switch_link(u, true);
	}
	if (!hello) {
		receive(u, GN_LINK, data, len);
	}
}

void gn_unit_modem(struct gn_unit *u, const uint8_t *data, size_t len, int64_t now)
{
	u->now = now;
	if (u->is.adapter.supply != GN_ON_CAPACITOR) {
		gn_plc_bytes(&u->is.adapter.plc, data, len, now);
	}
}

void gn_unit_bytes(struct gn_unit *u, const uint8_t *data, size_t len, int64_t now)
{
	u->now = now;
	while (len--) {
		gn_console_push(&u->is.terminal.console, *data++, now);
	}
}

void gn_unit_found(struct gn_unit *u, const char *name, int8_t strength)
{
	gn_tether_found(&u->is.terminal.tether, name, strength);
}

void gn_unit_scanned(struct gn_unit *u, int64_t now)
{
	u->now = now;
	gn_tether_scanned(&u->is.terminal.tether, now);
}

void gn_unit_joined(struct gn_unit *u, int64_t now)
{
	u->now = now;
	gn_tether_joined(&u->is.terminal.tether, now);
}

void gn_unit_lost(struct gn_unit *u, int64_t now)
{
	u->now = now;
	gn_tether_lost(&u->is.terminal.tether, now);
}

void gn_unit_keys_found(struct gn_unit *u, const uint8_t id[GN_FOUND_ID], int8_t strength)
{
	gn_wireless_found(&u->is.terminal.wireless, id, strength);
}

void gn_unit_keys_code(struct gn_unit *u, uint32_t code)
{
	gn_wireless_code(&u->is.terminal.wireless, code);
}

void gn_unit_keys_step(struct gn_unit *u, enum gn_keys_step step)
{
	gn_wireless_step(&u->is.terminal.wireless, step);
}

void gn_unit_keys_here(struct gn_unit *u, const struct gn_hid_map *map)
{
	gn_wireless_here(&u->is.terminal.wireless, map);
}

void gn_unit_keys_report(struct gn_unit *u, uint8_t report, const uint8_t *data, size_t len, int64_t now)
{
	u->now = now;
	gn_wireless_report(&u->is.terminal.wireless, report, data, len, now);
}
