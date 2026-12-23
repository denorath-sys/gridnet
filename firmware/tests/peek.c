/* SPDX-License-Identifier: GPL-3.0-only */
/* What the Python tests need to see of a struct gn_node. Not firmware. */
#include "node.h"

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
