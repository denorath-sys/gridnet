/* SPDX-License-Identifier: GPL-3.0-only */
/* How much of our airtime other people may spend (docs/threat-model.md D9). */
#ifndef GRIDNET_QUOTA_H
#define GRIDNET_QUOTA_H

#include "../router/router.h"

#define GN_MAX_ACCOUNTS 32 /* of acquaintances */

/* What everybody who has no account of their own shares. */
enum gn_account {
	GN_ACCOUNT_UNSIGNED, /* + interface + GN_INTERFACES * the one it came by */
	GN_ACCOUNT_STRANGERS = GN_INTERFACES * GN_INTERFACES, /* + interface */
	GN_ACCOUNT_STRANGERS_BROADCAST = GN_ACCOUNT_STRANGERS + GN_INTERFACES, /* + interface */
	GN_ACCOUNT_IDENT = GN_ACCOUNT_STRANGERS_BROADCAST + GN_INTERFACES, /* + interface */
	GN_ACCOUNT_IDENT_REMOTE = GN_ACCOUNT_IDENT + GN_INTERFACES,
	GN_ACCOUNT_STRANGERS_FROM_AIR, /* to the powerline */
	GN_ACCOUNT_IDENT_REQUESTS,
	GN_ACCOUNT_REFUSALS,
	GN_ACCOUNTS,
};

/* One number says it all about an account: when it will be full again. */
struct gn_quotas {
	int64_t shared[GN_ACCOUNTS];
	struct {
		int64_t full_at; /* 0 if this one is unused */
		struct gn_addr whose;
		uint8_t kind; /* interface, + GN_INTERFACES for broadcasts */
	} own[GN_MAX_ACCOUNTS];
};

/* These take what is asked for and return true, or refuse and take nothing. */

/* `airtime` microseconds for repeating what `whose` signed. */
bool gn_quota_acquaintance(struct gn_quotas *q, struct gn_addr whose, enum gn_interface iface, bool broadcast,
			   uint32_t airtime, int64_t now);
/* The same for unsigned packets and strangers that came in by `from`. */
bool gn_quota_unsigned(struct gn_quotas *q, enum gn_interface from, enum gn_interface iface, uint32_t airtime,
		       int64_t now);
bool gn_quota_strangers(struct gn_quotas *q, enum gn_interface from, enum gn_interface iface, bool broadcast,
			uint32_t airtime, int64_t now);

/* One packet about ourselves. */
bool gn_quota_ident(struct gn_quotas *q, enum gn_interface iface, int64_t now);
bool gn_quota_ident_remote(struct gn_quotas *q, int64_t now);
bool gn_quota_ident_request(struct gn_quotas *q, int64_t now);
bool gn_quota_refusal(struct gn_quotas *q, int64_t now);

#endif
