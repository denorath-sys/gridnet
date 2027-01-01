/* SPDX-License-Identifier: GPL-3.0-only */
/* A stand-in for the ESP32-C3: its side of the wire (docs/console.md), and a few people in the
 * mesh behind it. The program that includes it has radio_sends(), collects what is written
 * to esp.line, and calls radio_answers() with every frame. */
#ifndef ESP32_H
#define ESP32_H
#include <assert.h>
#include <string.h>

#include "archive.h"
#include "wire.h"

static void radio_sends(void *ctx, const uint8_t *data, size_t len);

static struct {
	struct gn_addr address;
	uint8_t news, step, keys_step, peer_iface;
	uint32_t id, seq;
	unsigned mails, outcomes, conflicts, found;
	struct {
		uint32_t id, seq;
		struct gn_addr src;
		uint8_t type, trust, known, hours, len, text[GN_LETTER_MAX];
	} mail[64];
	uint32_t outcome[64];
	bool deaf; /* it hangs */
	bool alone; /* its Adapter is gone */
	bool given_up;
	bool all_answer; /* Mehmet, too, who is away otherwise */
	struct gn_line line;
} esp;

static const struct gn_addr ayse = {{1, 3, 7, 15}}, mehmet = {{1, 3, 7, 21}}, shop = {{1, 3, 7, 99}},
			    unknown = {{1, 3, 8, 4}}, all = {{255, 255, 255, 255}};

static uint8_t *put32(uint8_t *p, uint32_t v)
{
	for (int i = 3; i >= 0; i--) {
		*p++ = (uint8_t)(v >> 8 * i);
	}
	return p;
}

static uint8_t *print_of(uint8_t *p, unsigned seed)
{
	for (unsigned i = 0; i < 6; i++) {
		const unsigned n = (seed * 7919 + i * 3571) % 10000;

		*p++ = (uint8_t)(n >> 8);
		*p++ = (uint8_t)n;
	}
	return p;
}

/* What the frame from the screen side gets for an answer. */
static void radio_answers(const uint8_t *f, size_t len)
{
	static const int8_t strength[] = {-44, -63, -71, -84};
	uint8_t a[GN_WIRE_MAX + 2] = {f[0] | GN_ANSWER, f[1], GN_OK}, *p = a + 3;
	const struct gn_addr none = {{0}};

	if (!memcmp(esp.address.b, none.b, 4) && f[0] != GN_HELLO && f[0] != GN_STATUS && f[0] != GN_SET_ADDRESS) {
		a[2] = GN_NO_ADDRESS;
		gn_wire_send(a, 3, radio_sends, NULL);
		return;
	}
	switch (f[0]) {
	case GN_HELLO:
		*p++ = GN_WIRE_VERSION;
		esp.news = GN_NEWS_MAIL | GN_NEWS_OUTCOME | GN_NEWS_STATUS | (esp.conflicts ? GN_NEWS_CONFLICT : 0);
		break;
	case GN_STATUS:
		memcpy(p, esp.address.b, 4);
		p += 4;
		/* Either the link to its Adapter or the mesh. */
		memcpy(p, esp.alone ? (const uint8_t[]){0, 0, 2, 6, 1, 0, 0, 0, 1} : (const uint8_t[]){0, 0, 1, 0, 2, 1, 0, 0, 1}, 9);
		p += 9;
		esp.news &= (uint8_t)~GN_NEWS_STATUS;
		break;
	case GN_NEXT:
		if (!esp.mails) {
			a[2] = GN_NONE;
			esp.news &= (uint8_t)~GN_NEWS_MAIL;
			break;
		}
		p = put32(p, esp.mail[0].id);
		memcpy(p, esp.mail[0].src.b, 4);
		p = put32(p + 4, esp.mail[0].seq);
		*p++ = esp.mail[0].type;
		*p++ = esp.mail[0].trust;
		*p++ = esp.mail[0].known;
		*p++ = 0;
		*p++ = esp.mail[0].hours;
		memcpy(p, esp.mail[0].text, esp.mail[0].len);
		p += esp.mail[0].len;
		break;
	case GN_REMOVE:
		if (esp.mails) {
			memmove(esp.mail, esp.mail + 1, --esp.mails * sizeof(esp.mail[0]));
		}
		break;
	case GN_SEND:
		assert(len >= 12);
		if (esp.outcomes == 32) {
			a[2] = GN_FULL;
			break;
		}
		p = put32(p, ++esp.seq);
		if (esp.all_answer || f[9] != 21) {
			esp.outcome[esp.outcomes++] = esp.seq;
			esp.news |= GN_NEWS_OUTCOME;
		}
		break;
	case GN_OUTCOME:
		if (!esp.outcomes) {
			a[2] = GN_NONE;
			esp.news &= (uint8_t)~GN_NEWS_OUTCOME;
			break;
		}
		p = put32(p, esp.outcome[0]);
		*p++ = !esp.given_up;
		break;
	case GN_TOLD:
		if (esp.outcomes) {
			memmove(esp.outcome, esp.outcome + 1, --esp.outcomes * sizeof(esp.outcome[0]));
		}
		break;
	case GN_PEER:
		*p++ = f[5] == 4 ? 0 : 2;
		*p++ = 1;
		*p++ = 1;
		*p++ = esp.conflicts && f[5] == 15;
		if (f[5] != 4) {
			p = print_of(p, f[5]);
		}
		break;
	case GN_CONFLICT:
		if (f[2] >= esp.conflicts) {
			a[2] = GN_NONE;
			esp.news &= (uint8_t)~GN_NEWS_CONFLICT;
			break;
		}
		memcpy(p, f[2] + 1u == esp.conflicts ? esp.address.b : ayse.b, 4); /* the last is our own */
		p = print_of(p + 4, f[2] + 1u == esp.conflicts ? 12 : 15);
		p = print_of(p, 77);
		memset(p, 9, 32);
		p += 32;
		break;
	case GN_ACCEPT:
		esp.conflicts -= esp.conflicts > 0;
		break;
	case GN_SET_ADDRESS:
		memcpy(esp.address.b, f + 2, 4);
		break;
	case GN_PAIR_SEEK:
		esp.step = GN_PAIR_SEEKING;
		esp.found = 0;
		break;
	case GN_PAIR_CHOOSE:
		esp.step = GN_PAIR_CODE;
		esp.news |= GN_NEWS_PAIRING;
		break;
	case GN_PAIR_ENTER:
		assert(len == 6);
		esp.step = memcmp(f + 2, "2461", 4) ? GN_PAIR_WRONG : GN_PAIR_DONE;
		esp.news |= GN_NEWS_PAIRING;
		break;
	case GN_PAIR_STOP:
		esp.step = GN_PAIR_IDLE;
		break;
	case GN_PAIR_STATE:
		*p++ = esp.step;
		for (uint8_t i = 0; i < esp.found; i++) {
			memset(p, i + 1, 8);
			p[8] = i == 1;
			p[9] = (uint8_t)strength[i];
			p += 10;
		}
		esp.news &= (uint8_t)~GN_NEWS_PAIRING;
		break;
	case GN_KEYS_SEEK:
		esp.keys_step = GN_KEYS_SEEKING;
		esp.found = 0;
		break;
	case GN_KEYS_CHOOSE:
		assert(len == 10);
		esp.keys_step = GN_KEYS_CODE;
		esp.news |= GN_NEWS_KEYS;
		break;
	case GN_KEYS_STOP:
		esp.keys_step = esp.keys_step == GN_KEYS_HERE ? GN_KEYS_HERE : GN_KEYS_NONE;
		esp.news &= (uint8_t)~GN_NEWS_KEYS;
		break;
	case GN_KEYS_FORGET:
		esp.keys_step = GN_KEYS_NONE;
		break;
	case GN_KEYS_STATE:
		*p++ = esp.keys_step;
		p = put32(p, esp.keys_step == GN_KEYS_CODE ? 40718 : 0);
		for (uint8_t i = 0; i < esp.found; i++) {
			memset(p, i + 1, 8);
			p[8] = 0;
			p[9] = (uint8_t)strength[i];
			p += 10;
		}
		esp.news &= (uint8_t)~GN_NEWS_KEYS;
		break;
	case GN_CALL_ALL:
		break;
	default:
		assert(false);
	}
	gn_wire_send(a, a[2] ? 3 : (size_t)(p - a), radio_sends, NULL);
}

static void arrives(struct gn_addr from, uint8_t type, uint8_t trust, bool known, uint8_t hours, const char *text)
{
	const unsigned i = esp.mails;

	if (i == 64) {
		return;
	}
	esp.mail[i].id = ++esp.id;
	esp.mail[i].seq = esp.id;
	esp.mail[i].src = from;
	esp.mail[i].type = type;
	esp.mail[i].trust = trust;
	esp.mail[i].known = known;
	esp.mail[i].hours = hours;
	esp.mail[i].len = (uint8_t)strlen(text);
	memcpy(esp.mail[i].text, text, strlen(text));
	esp.mails++;
	esp.news |= GN_NEWS_MAIL;
}

static void radio_key(uint32_t key, bool repeated)
{
	uint8_t frame[5 + 2] = {GN_KEY, 0, (uint8_t)(key >> 8), (uint8_t)key, repeated};

	gn_wire_send(frame, 5, radio_sends, NULL);
}

/* What it says on its own once in a second. */
static void radio_news(void)
{
	uint8_t frame[3 + 2] = {GN_NEWS, 0, esp.news};

	if (esp.news && !esp.deaf) {
		gn_wire_send(frame, 3, radio_sends, NULL);
	}
}

#endif
