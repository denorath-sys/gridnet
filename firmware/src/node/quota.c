/* SPDX-License-Identifier: GPL-3.0-only */
#include "quota.h"

#include <string.h>

/* An allowance is a burst and a rate. Here the rate is `per`: how many
 * milliseconds it takes to earn one unit. The unit is a millisecond of airtime
 * or a packet. */
struct allowance {
	uint32_t burst;
	uint32_t per;
};

static const struct allowance relay_known = {10000, 50};      /* 10 s, then 2 % of the channel */
static const struct allowance relay_strangers = {30000, 10};  /* 30 s, then 10 % */
static const struct allowance relay_unsigned = {30000, 5};    /* 30 s, then 20 % */
static const struct allowance broadcast_any = {3000, 500};    /* 3 s, then 0.2 % */
static const struct allowance ident_answers = {4, 300000};    /* 4, then one per 5 min */
static const struct allowance ident_remote = {32, 120000};    /* 32, then one per 2 min */
static const struct allowance ident_requests = {32, 60000};   /* 32, then one per min */
static const struct allowance refusals = {5, 300000};         /* 5, then one per 5 min */

static bool spend(int64_t *full_at, const struct allowance *a, int64_t cost, int64_t now)
{
	const int64_t after = (*full_at > now ? *full_at : now) + cost;

	if (after - now > (int64_t)a->burst * a->per) {
		return false;
	}
	*full_at = after;
	return true;
}

static int64_t airtime_cost(const struct allowance *a, uint32_t airtime)
{
	return ((int64_t)airtime * a->per + 999) / 1000;
}

bool gn_quota_acquaintance(struct gn_quotas *q, struct gn_addr whose, enum gn_interface iface, bool broadcast,
			   uint32_t airtime, int64_t now)
{
	const struct allowance *a = broadcast ? &broadcast_any : &relay_known;
	const uint8_t kind = (uint8_t)(iface + (broadcast ? GN_INTERFACES : 0));
	size_t slot = 0;
	int64_t full_at = 0;

	for (size_t n = 0; n < GN_MAX_ACCOUNTS; n++) {
		if (q->own[n].full_at && q->own[n].kind == kind &&
		    memcmp(q->own[n].whose.b, whose.b, GN_ADDR_SIZE) == 0) {
			return spend(&q->own[n].full_at, a, airtime_cost(a, airtime), now);
		}
		/* The one closest to being full again makes room: forgetting it
		 * gives away the least. */
		if (q->own[n].full_at < q->own[slot].full_at) {
			slot = n;
		}
	}
	if (!spend(&full_at, a, airtime_cost(a, airtime), now)) {
		return false;
	}
	q->own[slot].full_at = full_at;
	q->own[slot].whose = whose;
	q->own[slot].kind = kind;
	return true;
}

bool gn_quota_unsigned(struct gn_quotas *q, enum gn_interface iface, uint32_t airtime, int64_t now)
{
	return spend(&q->shared[GN_ACCOUNT_UNSIGNED + iface], &relay_unsigned, airtime_cost(&relay_unsigned, airtime),
		     now);
}

bool gn_quota_strangers(struct gn_quotas *q, enum gn_interface iface, bool broadcast, uint32_t airtime, int64_t now)
{
	const struct allowance *a = broadcast ? &broadcast_any : &relay_strangers;
	const int account = broadcast ? GN_ACCOUNT_STRANGERS_BROADCAST : GN_ACCOUNT_STRANGERS;

	return spend(&q->shared[account + (int)iface], a, airtime_cost(a, airtime), now);
}

bool gn_quota_ident(struct gn_quotas *q, enum gn_interface iface, int64_t now)
{
	return spend(&q->shared[GN_ACCOUNT_IDENT + iface], &ident_answers, ident_answers.per, now);
}

bool gn_quota_ident_remote(struct gn_quotas *q, int64_t now)
{
	return spend(&q->shared[GN_ACCOUNT_IDENT_REMOTE], &ident_remote, ident_remote.per, now);
}

bool gn_quota_ident_request(struct gn_quotas *q, int64_t now)
{
	return spend(&q->shared[GN_ACCOUNT_IDENT_REQUESTS], &ident_requests, ident_requests.per, now);
}

bool gn_quota_refusal(struct gn_quotas *q, int64_t now)
{
	return spend(&q->shared[GN_ACCOUNT_REFUSALS], &refusals, refusals.per, now);
}
