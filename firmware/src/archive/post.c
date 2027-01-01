/* SPDX-License-Identifier: GPL-3.0-only */
#include "post.h"

#include <string.h>

enum { RETRY = 60000 }; /* ms */

void gn_post_init(struct gn_post *p, struct gn_archive *archive, struct gn_screen *screen,
		  const struct gn_post_callbacks *cb)
{
	memset(p, 0, sizeof(*p));
	p->archive = archive;
	p->screen = screen;
	p->cb = *cb;
	p->news = GN_NEWS_MAIL | GN_NEWS_OUTCOME | GN_NEWS_STATUS;
	p->seq = archive->seq;
	p->again_at = INT64_MIN;
}

static bool stored(struct gn_post *p, bool ok, int64_t now)
{
	if (p->trouble == ok) {
		p->trouble = !ok;
		p->cb.trouble(p->cb.ctx, !ok);
	}
	if (!ok) {
		p->again_at = now + RETRY;
	}
	return ok;
}

static bool is_nobody(struct gn_addr a)
{
	return !(a.b[0] | a.b[1] | a.b[2] | a.b[3]);
}

static bool is_broadcast(struct gn_addr a)
{
	return (a.b[0] & a.b[1] & a.b[2] & a.b[3]) == 0xFF;
}

/* Store what the ESP32-C3 said about p->letter. If that fails now, it is kept and
 * tried again, for else the letter would go out a second time. */
static bool store_result(struct gn_post *p, int64_t now)
{
	if (!stored(p, gn_archive_update(p->archive, &p->letter, (enum gn_letter_state)p->result, p->got), now)) {
		return false;
	}
	p->result = GN_LETTER_NONE;
	p->seq = p->got > p->seq ? p->got : p->seq;
	p->cb.changed(p->cb.ctx, p->letter.box);
	return true;
}

static void sent(struct gn_post *p, enum gn_letter_state state, uint32_t seq, int64_t now)
{
	p->result = (uint8_t)state;
	p->got = seq;
	store_result(p, now);
}

static bool send_letter(struct gn_post *p, int64_t now)
{
	uint8_t text[GN_LETTER_MAX];

	if (!p->archive->unsent) {
		return false;
	}
	if (!gn_archive_unsent(p->archive, &p->letter, text)) {
		return !stored(p, !p->archive->unsent, now);
	}
	if (p->letter.type == GN_BROADCAST) {
		p->asked = GN_CALL_ALL;
		return gn_screen_broadcast(p->screen, text, p->letter.len, now);
	}
	p->asked = GN_SEND;
	return gn_screen_send(p->screen, p->seq, p->letter.who, GN_MSG, p->letter.is_signed, text, p->letter.len, now);
}

static bool send_for_app(struct gn_post *p, int64_t now)
{
	p->app.asked = true;
	if (is_broadcast(p->app.to)) {
		p->asked = GN_CALL_ALL;
		return gn_screen_broadcast(p->screen, p->app.text, p->app.len, now);
	}
	p->asked = GN_SEND;
	return gn_screen_send(p->screen, p->seq, p->app.to, GN_APP_DATA, false, p->app.text, p->app.len, now);
}

void gn_post_run(struct gn_post *p, int64_t now)
{
	if (gn_screen_busy(p->screen) || now < p->again_at) {
		return;
	}
	p->again_at = INT64_MIN;
	if (p->result && !store_result(p, now)) {
		return;
	}
	p->asked = 0;
	if (!p->has_status || is_nobody(p->status.address)) {
		/* Without an address nothing else is answered, and the user has to choose one. */
		if (p->news & GN_NEWS_STATUS) {
			p->asked = GN_STATUS;
			gn_screen_ask(p->screen, GN_STATUS, now);
		}
	} else if (p->mail_id) {
		p->asked = GN_REMOVE;
		gn_screen_remove(p->screen, p->mail_id, now);
	} else if (p->told) {
		p->asked = GN_TOLD;
		gn_screen_told(p->screen, p->told, now);
	} else if (!p->full && send_letter(p, now)) {
		/* Before any outcome is asked for. If the power failed before its SEQ was stored,
		 * the outcome may be that of this one, and nobody would know. */
		return;
	} else if (p->news & GN_NEWS_OUTCOME) {
		p->asked = GN_OUTCOME;
		gn_screen_ask(p->screen, GN_OUTCOME, now);
	} else if (p->news & GN_NEWS_MAIL) {
		p->asked = GN_NEXT;
		gn_screen_fetch(p->screen, 0, now);
	} else if (!p->full && p->app.waiting) {
		send_for_app(p, now);
	} else if (p->news & GN_NEWS_STATUS) {
		p->asked = GN_STATUS;
		gn_screen_ask(p->screen, GN_STATUS, now);
	}
}

int64_t gn_post_next(const struct gn_post *p)
{
	return p->again_at == INT64_MIN ? INT64_MAX : p->again_at;
}

static void on_mail(struct gn_post *p, const struct gn_mail *m, int64_t now)
{
	const uint32_t time = p->cb.time(p->cb.ctx), age = m->hours * 3600u;
	struct gn_letter l = {.who = m->src, .time = time > age ? time - age : 0, .id = m->id, .seq = m->seq,
			      .type = m->type, .trust = (uint8_t)m->trust, .len = m->len};

	if (stored(p, gn_archive_receive(p->archive, &l, m->known || p->cb.named(p->cb.ctx, m->src), m->text, p->cb.installed, p->cb.ctx), now)) {
		p->mail_id = m->id;
		if (l.box != GN_NO_BOX) {
			p->cb.changed(p->cb.ctx, l.box);
		}
	}
}

static void on_sent(struct gn_post *p, const struct gn_reply *r, int64_t now)
{
	const bool app = p->app.asked;

	p->app.asked = false;
	switch (r->status) {
	case GN_OK:
		if (app) {
			p->app.waiting = false;
			if (r->kind == GN_SEND) {
				p->seq = r->is.seq > p->seq ? r->is.seq : p->seq;
			}
		} else if (r->kind == GN_CALL_ALL) {
			sent(p, GN_LETTER_DELIVERED, 0, now);
		} else {
			sent(p, GN_LETTER_SENT, r->is.seq, now);
		}
		break;
	case GN_BAD:
	case GN_TOO_LONG:
		if (app) {
			p->app.waiting = false;
		} else {
			sent(p, GN_LETTER_REFUSED, 0, now);
		}
		break;
	case GN_FULL:
		p->full = true; /* until there is an outcome */
		p->news |= GN_NEWS_OUTCOME;
		break;
	default:
		p->again_at = now + RETRY;
	}
}

bool gn_post_reply(struct gn_post *p, const struct gn_reply *r, int64_t now)
{
	if (r->kind != p->asked) {
		return false;
	}
	p->asked = 0;
	p->again_at = INT64_MIN;
	switch (r->kind) {
	case GN_REMOVE:
		p->mail_id = 0;
		break;
	case GN_TOLD:
		p->told = 0;
		break;
	case GN_OUTCOME:
		if (r->status == GN_OK) {
			p->full = false;
			if (stored(p, gn_archive_settle(p->archive, r->is.outcome.seq, r->is.outcome.acknowledged), now)) {
				p->told = r->is.outcome.seq;
				p->cb.changed(p->cb.ctx, GN_NO_BOX);
			}
		} else if (r->status == GN_NONE) {
			p->news &= (uint8_t)~GN_NEWS_OUTCOME;
		} else {
			p->again_at = now + RETRY;
		}
		break;
	case GN_NEXT:
		if (r->status == GN_OK) {
			on_mail(p, &r->is.mail, now);
		} else if (r->status == GN_NONE) {
			p->news &= (uint8_t)~GN_NEWS_MAIL;
		} else {
			p->again_at = now + RETRY;
		}
		break;
	case GN_STATUS:
		p->news &= (uint8_t)~GN_NEWS_STATUS;
		if (r->status == GN_OK) {
			p->status = r->is.status;
			p->has_status = true;
			p->cb.changed(p->cb.ctx, GN_NO_BOX);
		}
		break;
	default:
		on_sent(p, r, now);
	}
	return true;
}

void gn_post_news(struct gn_post *p, uint8_t news)
{
	p->news |= news & (GN_NEWS_MAIL | GN_NEWS_OUTCOME | GN_NEWS_STATUS);
	if (news & GN_NEWS_STATUS && !p->trouble) {
		p->again_at = INT64_MIN; /* it may have an address now */
	}
}

void gn_post_live(struct gn_post *p, struct gn_addr src, uint8_t type, enum gn_trust trust, const uint8_t *text,
		  size_t len)
{
	struct gn_letter l = {.who = src, .time = p->cb.time(p->cb.ctx), .type = type, .trust = (uint8_t)trust,
			      .len = (uint8_t)(len < 255 ? len : 255)};

	/* We are not told whether the ESP32-C3 knows them. Nothing can be done if this fails. */
	if (type == GN_BROADCAST && gn_archive_receive(p->archive, &l, p->cb.named(p->cb.ctx, src), text, p->cb.installed, p->cb.ctx) &&
	    l.box != GN_NO_BOX) {
		p->cb.changed(p->cb.ctx, l.box);
	}
}

bool gn_post_app_send(struct gn_post *p, const struct gn_app_name *app, struct gn_addr to, const uint8_t *text,
		      size_t len)
{
	const bool broadcast = is_broadcast(to);

	if (p->app.waiting || len > GN_LETTER_MAX - GN_APP_NAME_SIZE) {
		return false;
	}
	if (broadcast) {
		memcpy(p->app.text, text, len);
	}
	p->app.len = (uint8_t)(broadcast ? len : gn_app_wrap(p->app.text, app, text, len));
	p->app.to = to;
	p->app.waiting = true;
	return true;
}
