/* SPDX-License-Identifier: GPL-3.0-only */
/* What the Python tests need to see of struct gn_node and gn_auth, and to
 * change. Not firmware. */
#include <string.h>

#include "auth.h"
#include "forth.h"
#include "inbox.h"
#include "node.h"
#include "pairing.h"
#include "storage.h"

size_t peek_size(void);
struct gn_router *peek_router(struct gn_node *n);
size_t peek_outbox(const struct gn_node *n, uint32_t *seqs);
uint32_t peek_seq(const struct gn_node *n);
void peek_skip_to(struct gn_node *n, uint32_t seq);
void peek_forget_recent(struct gn_node *n);
void peek_send_routing(struct gn_node *n, enum gn_interface iface, enum gn_type type, const uint8_t *payload,
		       size_t len, int64_t now);

size_t peek_size(void)
{
	return sizeof(struct gn_node);
}

struct gn_router *peek_router(struct gn_node *n)
{
	return &n->router;
}

size_t peek_outbox(const struct gn_node *n, uint32_t *seqs)
{
	for (size_t i = 0; i < n->outbox_count; i++) {
		seqs[i] = n->outbox[i].seq;
	}
	return n->outbox_count;
}

uint32_t peek_seq(const struct gn_node *n)
{
	return n->seq;
}

void peek_skip_to(struct gn_node *n, uint32_t seq)
{
	n->seq = seq;
}

void peek_forget_recent(struct gn_node *n)
{
	n->recent_ring = (struct gn_ring){0, 0};
}

void peek_send_routing(struct gn_node *n, enum gn_interface iface, enum gn_type type, const uint8_t *payload,
		       size_t len, int64_t now)
{
	n->now = now;
	n->router.cb.send(n->router.cb.ctx, iface, type, payload, len);
}

/* The simulator's tests hand out keys and hours by decree. */
size_t peek_auth_size(void);
const struct gn_peer_record *peek_peer(const struct gn_auth *a, size_t slot);
void peek_set_hours(struct gn_auth *a, size_t slot, uint8_t hours);
int peek_set_key(struct gn_auth *a, struct gn_addr addr, const uint8_t *key);
void peek_forget(struct gn_auth *a, size_t slot);
size_t peek_conflicts(const struct gn_auth *a, struct gn_addr *addrs, uint8_t (*keys)[GN_KEY_SIZE]);

size_t peek_auth_size(void)
{
	return sizeof(struct gn_auth);
}

const struct gn_peer_record *peek_peer(const struct gn_auth *a, size_t slot)
{
	return a->peer[slot].flags & 1 ? &a->peer[slot].rec : NULL;
}

void peek_set_hours(struct gn_auth *a, size_t slot, uint8_t hours)
{
	a->peer[slot].rec.hours = hours;
	a->cb.store_peer(a->cb.ctx, (uint8_t)slot, &a->peer[slot].rec);
}

size_t peek_conflicts(const struct gn_auth *a, struct gn_addr *addrs, uint8_t (*keys)[GN_KEY_SIZE])
{
	for (size_t i = 0; i < a->conflicts; i++) {
		addrs[i] = a->conflict[i].addr;
		for (size_t k = 0; k < GN_KEY_SIZE; k++) {
			keys[i][k] = a->conflict[i].key[k];
		}
	}
	return a->conflicts;
}

int peek_set_key(struct gn_auth *a, struct gn_addr addr, const uint8_t *key)
{
	struct gn_peer_record rec = {0};

	if (gn_auth_accept(a, addr, key)) {
		return 0;
	}
	rec.addr = addr;
	memcpy(rec.key, key, GN_KEY_SIZE);
	for (size_t i = 0; i < GN_MAX_PEERS; i++) {
		if (!peek_peer(a, i)) {
			gn_auth_load_peer(a, (uint8_t)i, &rec);
			a->cb.store_peer(a->cb.ctx, (uint8_t)i, &rec);
			return 0;
		}
	}
	return -1;
}

void peek_forget(struct gn_auth *a, size_t slot)
{
	memset(&a->peer[slot], 0, sizeof(a->peer[slot]));
}

/* A flash in memory. */
size_t peek_storage_size(void);
bool peek_storage_mount(struct gn_storage *s, uint8_t *memory, uint32_t sectors);
void peek_storage_state(const struct gn_storage *s, uint32_t *seq, bool *introduced);

static bool flash_read(void *ctx, uint32_t addr, void *data, size_t len)
{
	memcpy(data, (uint8_t *)ctx + addr, len);
	return true;
}

static bool flash_erase(void *ctx, uint32_t sector)
{
	memset((uint8_t *)ctx + sector * GN_SECTOR_SIZE, 0xFF, GN_SECTOR_SIZE);
	return true;
}

static bool flash_program(void *ctx, uint32_t addr, const void *data, size_t len)
{
	const uint8_t *from = data;

	for (size_t i = 0; i < len; i++) {
		((uint8_t *)ctx)[addr + i] &= from[i];
	}
	return true;
}

size_t peek_storage_size(void)
{
	return sizeof(struct gn_storage);
}

bool peek_storage_mount(struct gn_storage *s, uint8_t *memory, uint32_t sectors)
{
	const struct gn_flash flash = {memory, sectors, flash_read, flash_erase, flash_program};

	return gn_storage_mount(s, &flash);
}

void peek_storage_state(const struct gn_storage *s, uint32_t *seq, bool *introduced)
{
	struct gn_node_config cfg;

	gn_storage_load_config(s, &cfg);
	*seq = cfg.seq;
	*introduced = cfg.introduced;
}

size_t peek_inbox_size(void);
void peek_inbox_init(struct gn_inbox *in, struct gn_storage *s, struct gn_auth *a,
		     void (*arrived)(void *ctx, const struct gn_packet *pkt, enum gn_trust trust, uint32_t id));

size_t peek_inbox_size(void)
{
	return sizeof(struct gn_inbox);
}

void peek_inbox_init(struct gn_inbox *in, struct gn_storage *s, struct gn_auth *a,
		     void (*arrived)(void *ctx, const struct gn_packet *pkt, enum gn_trust trust, uint32_t id))
{
	memset(in, 0, sizeof(*in));
	in->storage = s;
	in->auth = a;
	in->arrived = arrived;
}

size_t peek_adapter_size(void);
size_t peek_terminal_size(void);
const uint8_t *peek_adapter_id(const struct gn_adapter *a);
int peek_adapter_tries(const struct gn_adapter *a);

size_t peek_adapter_size(void)
{
	return sizeof(struct gn_adapter);
}

size_t peek_terminal_size(void)
{
	return sizeof(struct gn_terminal);
}

const uint8_t *peek_adapter_id(const struct gn_adapter *a)
{
	return a->id;
}

int peek_adapter_tries(const struct gn_adapter *a)
{
	return a->tries;
}

size_t peek_forth_size(void);
size_t peek_forth_depth(const struct gn_forth *f);
int peek_forth_stack(const struct gn_forth *f, size_t i, int32_t *value, uint8_t *text);

size_t peek_forth_size(void)
{
	return sizeof(struct gn_forth);
}

size_t peek_forth_depth(const struct gn_forth *f)
{
	return f->depth;
}

static uint8_t forth_byte(const struct gn_forth *f, uint32_t addr)
{
	uint32_t line = addr / GN_FORTH_LINE;
	uint8_t data[GN_FORTH_LINE];

	if (f->tag[line % GN_FORTH_LINES] == line + 1) {
		return f->cache[line % GN_FORTH_LINES][addr % GN_FORTH_LINE];
	}
	f->host.read(f->host.ctx, line * GN_FORTH_LINE, data);
	return data[addr % GN_FORTH_LINE];
}

/* The length of the string, or -1 for a number. */
int peek_forth_stack(const struct gn_forth *f, size_t i, int32_t *value, uint8_t *text)
{
	int len;

	*value = f->stack[i];
	if (!(f->is_string[i / 8] >> i % 8 & 1)) {
		return -1;
	}
	len = forth_byte(f, (uint32_t)*value);
	for (int k = 0; k < len; k++) {
		text[k] = forth_byte(f, (uint32_t)(*value + 1 + k));
	}
	return len;
}
