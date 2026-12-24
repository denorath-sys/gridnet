/* SPDX-License-Identifier: GPL-3.0-only */
#include "storage.h"

#include <string.h>

#include "monocypher.h"

/* Sectors kept free. One is needed to begin the next; the others are for those
 * that turn out to be broken. */
#define SPARE 4

#define MAGIC 0x31534E47u /* "GNS1", the format */
#define SECTOR_HEADER 16
#define PAYLOAD_MAX (GN_RECORD_MAX - GN_RECORD_HEADER - 2)

/* A record is CRC32, type, length and payload, padded with 0xFF. */
enum record {
	/* The first in a sector says that everything worth keeping from the
	 * sector it replaces has been copied. Without it, the sector does not
	 * count. */
	STATE = 1, /* seq, week hours, introduced, hours, last id */
	IDENTITY,  /* address, seed */
	PEER,      /* slot, generation, struct gn_peer_record */
	NUMBERS,   /* slot, generation, delivered numbers */
	MESSAGE,   /* dst, seq, age, type, is_signed, text */
	AGE,       /* seq, age */
	SETTLED,   /* seq */
	KEPT,      /* id, hour, src, seq, type, trust and known, text */
	DROPPED,   /* id */
	LINKS,     /* for each: address, key, Wi-Fi key */
	RECORD_TYPES, /* everything from here on is not ours */
};

#define NUMBERS_IN_RECORD ((PAYLOAD_MAX - 5) / 4)
#define MESSAGE_FIELDS 14
#define KEPT_FIELDS 18
#define KNOWN 0x80 /* beside the trust */
#define STATE_LEN 14
#define LINK_LEN (GN_ADDR_SIZE + GN_KEY_SIZE + GN_WIFI_KEY_SIZE)

/* --------------------------------- bytes ---------------------------------- */

static uint32_t crc32(const uint8_t *data, size_t len)
{
	uint32_t crc = UINT32_MAX;

	for (size_t i = 0; i < len; i++) {
		crc ^= data[i];
		for (int bit = 0; bit < 8; bit++) {
			crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0);
		}
	}
	return ~crc;
}

static uint8_t *put32(uint8_t *to, uint32_t x)
{
	for (int i = 0; i < 4; i++) {
		*to++ = (uint8_t)(x >> (8 * i));
	}
	return to;
}

static uint32_t get32(const uint8_t *from)
{
	return (uint32_t)from[0] | (uint32_t)from[1] << 8 | (uint32_t)from[2] << 16 | (uint32_t)from[3] << 24;
}

static size_t padded(size_t len)
{
	return (len + GN_WRITE_ALIGN - 1) / GN_WRITE_ALIGN * GN_WRITE_ALIGN;
}

static uint32_t start_of(const struct gn_storage *s, uint32_t sector)
{
	return sector % s->flash.sectors * GN_SECTOR_SIZE;
}

/* --------------------------------- reading -------------------------------- */

/* The record at `at` into s->in. Returns its size, or 0 if there is no valid
 * one, which also ends the sector: what comes after a write that was cut short
 * cannot be found. */
static size_t read_record(struct gn_storage *s, uint32_t at)
{
	const uint32_t left = GN_SECTOR_SIZE - at % GN_SECTOR_SIZE;
	size_t len;

	if (left == GN_SECTOR_SIZE || left < GN_RECORD_HEADER || /* the sector was full */
	    !s->flash.read(s->flash.ctx, at, s->in, GN_RECORD_HEADER)) {
		return 0;
	}
	len = GN_RECORD_HEADER + (size_t)s->in[5];
	if (s->in[4] < STATE || s->in[4] >= RECORD_TYPES || s->in[5] > PAYLOAD_MAX || len > left ||
	    !s->flash.read(s->flash.ctx, at + GN_RECORD_HEADER, s->in + GN_RECORD_HEADER, s->in[5]) ||
	    crc32(s->in + 4, len - 4) != get32(s->in)) {
		return 0;
	}
	return padded(len);
}

/* Is the sector `number` there, and complete? Then `oldest` is the first that
 * counted when it was begun. */
static bool read_sector(struct gn_storage *s, uint32_t place, uint32_t *number, uint32_t *oldest)
{
	uint8_t header[SECTOR_HEADER];
	const uint32_t at = place * GN_SECTOR_SIZE;

	if (!s->flash.read(s->flash.ctx, at, header, sizeof(header)) || get32(header) != MAGIC ||
	    get32(header + 12) != crc32(header, 12)) {
		return false;
	}
	*number = get32(header + 4);
	*oldest = get32(header + 8);
	if (*number % s->flash.sectors != place) {
		return false;
	}
	for (uint32_t i = SECTOR_HEADER; i < GN_SECTOR_SIZE;) {
		const size_t size = read_record(s, at + i);

		if (size == 0) {
			return false;
		}
		if (s->in[4] == STATE) {
			return true;
		}
		i += (uint32_t)size;
	}
	return false;
}

static struct gn_stored_message *find(struct gn_storage *s, uint32_t seq)
{
	for (size_t i = 0; i < GN_MAX_OUTBOX; i++) {
		if (s->message[i].at && s->message[i].seq == seq) {
			return &s->message[i];
		}
	}
	return NULL;
}

static struct gn_kept *find_kept(struct gn_storage *s, uint32_t id)
{
	for (size_t i = 0; id && i < GN_MAX_KEPT; i++) {
		if (s->kept[i].id == id) {
			return &s->kept[i];
		}
	}
	return NULL;
}

static struct gn_kept *free_kept(struct gn_storage *s)
{
	for (size_t i = 0; i < GN_MAX_KEPT; i++) {
		if (!s->kept[i].id) {
			return &s->kept[i];
		}
	}
	return NULL;
}

/* Take note of the record in s->in, which is at `at`. In the order they were
 * written, but a copy may be newer than what replaced the original. */
static void apply(struct gn_storage *s, uint32_t at)
{
	const uint8_t *p = s->in + GN_RECORD_HEADER;
	struct gn_stored_message *m;
	struct gn_kept *k;

	switch (s->in[4]) {
	case STATE:
		if (get32(p) > s->seq) {
			s->seq = get32(p); /* never back: a number used twice is worse */
		}
		s->week_hours = p[4];
		s->introduced = p[5];
		s->hours = get32(p + 6);
		if (get32(p + 10) > s->last_id) {
			s->last_id = get32(p + 10);
		}
		break;
	case IDENTITY:
		s->identity_at = at;
		break;
	case LINKS:
		s->links_at = at;
		break;
	case PEER:
		if (get32(p + 1) >= s->peer[p[0]].generation) {
			s->peer[p[0]].at = at;
			s->peer[p[0]].generation = get32(p + 1);
		}
		/* fall through */
	case NUMBERS:
		if (get32(p + 1) > s->generation) {
			s->generation = get32(p + 1);
		}
		break;
	case MESSAGE:
		m = find(s, get32(p + 4));
		for (size_t i = 0; !m && i < GN_MAX_OUTBOX; i++) {
			if (!s->message[i].at) {
				m = &s->message[i];
				m->seq = get32(p + 4);
				m->age = get32(p + 8);
			}
		}
		if (m) {
			m->at = at;
		}
		break;
	case AGE:
		m = find(s, get32(p));
		if (m) {
			m->age = get32(p + 4);
		}
		break;
	case SETTLED:
		m = find(s, get32(p));
		if (m) {
			m->at = 0;
		}
		break;
	case KEPT:
		k = find_kept(s, get32(p));
		k = k ? k : free_kept(s);
		if (k) {
			k->id = get32(p);
			k->at = at;
			memcpy(k->src.b, p + 8, GN_ADDR_SIZE);
			k->type = p[16];
			k->known = p[17] & KNOWN;
		}
		if (get32(p) > s->last_id) {
			s->last_id = get32(p);
		}
		break;
	case DROPPED:
		k = find_kept(s, get32(p));
		if (k) {
			k->id = 0;
		}
		break;
	default:
		break;
	}
}

/* Would losing the record in s->in, which is at `at`, lose anything? */
static bool matters(struct gn_storage *s, uint32_t at)
{
	const uint8_t *p = s->in + GN_RECORD_HEADER;
	const struct gn_stored_message *m;
	const struct gn_kept *k;

	switch (s->in[4]) {
	case IDENTITY:
		return s->identity_at == at;
	case LINKS:
		return s->links_at == at;
	case PEER:
		return s->peer[p[0]].at == at;
	case NUMBERS:
		return get32(p + 1) == s->peer[p[0]].generation || get32(p + 1) == s->writing;
	case MESSAGE:
		m = find(s, get32(p + 4));
		return m && m->at == at;
	case KEPT:
		k = find_kept(s, get32(p));
		return k && k->at == at;
	default:
		/* A new STATE is in every sector. The message an AGE, a SETTLED
		 * or a DROPPED is about was in an older sector: it is gone, or
		 * has been copied, with its age. */
		return false;
	}
}

/* --------------------------------- writing -------------------------------- */

/* Put `len` bytes from `data` at `at`, and make sure. */
static bool program(struct gn_storage *s, uint32_t at, const uint8_t *data, size_t len)
{
	uint8_t check[32];

	if (!s->flash.program(s->flash.ctx, at, data, len)) {
		return false;
	}
	for (size_t i = 0; i < len; i += sizeof(check)) {
		const size_t part = len - i < sizeof(check) ? len - i : sizeof(check);

		if (!s->flash.read(s->flash.ctx, at + (uint32_t)i, check, part) || memcmp(check, data + i, part) != 0) {
			return false;
		}
	}
	return true;
}

/* Header and padding for the `len` bytes of payload at record + 6. Returns the
 * size in flash. */
static size_t finish(uint8_t *record, enum record type, size_t len)
{
	const size_t size = padded(GN_RECORD_HEADER + len);

	record[4] = (uint8_t)type;
	record[5] = (uint8_t)len;
	put32(record, crc32(record + 4, len + 2));
	memset(record + GN_RECORD_HEADER + len, 0xFF, size - GN_RECORD_HEADER - len);
	return size;
}

static size_t make_state(const struct gn_storage *s, uint8_t *record)
{
	uint8_t *p = put32(record + GN_RECORD_HEADER, s->seq);

	*p++ = s->week_hours;
	*p++ = s->introduced;
	p = put32(p, s->hours);
	put32(p, s->last_id);
	return finish(record, STATE, STATE_LEN);
}

/* Write the header of sector `number`, copy what matters from sector `from`
 * (0 for none), and declare it complete. */
static bool fill_sector(struct gn_storage *s, uint32_t number, uint32_t oldest, uint32_t from, uint32_t *end)
{
	const uint32_t to = start_of(s, number);
	uint8_t header[SECTOR_HEADER], state[GN_RECORD_HEADER + STATE_LEN + GN_WRITE_ALIGN];
	size_t size;

	put32(header, MAGIC);
	put32(header + 4, number);
	put32(header + 8, oldest);
	put32(header + 12, crc32(header, 12));
	if (!s->flash.erase(s->flash.ctx, number % s->flash.sectors) || !program(s, to, header, sizeof(header))) {
		return false;
	}
	*end = SECTOR_HEADER;
	if (from) {
		const uint32_t at = start_of(s, from);

		for (uint32_t i = SECTOR_HEADER; (size = read_record(s, at + i)) != 0; i += (uint32_t)size) {
			if (matters(s, at + i)) {
				if (s->in[4] == MESSAGE) {
					/* With its age: the last AGE comes before it now. */
					uint8_t *p = s->in + GN_RECORD_HEADER;

					put32(p + 8, find(s, get32(p + 4))->age);
				}
				finish(s->in, (enum record)s->in[4], s->in[5]);
				if (!program(s, to + *end, s->in, size)) {
					return false;
				}
				*end += (uint32_t)size;
			}
		}
	}
	size = make_state(s, state);
	if (!program(s, to + *end, state, size)) {
		return false;
	}
	*end += (uint32_t)size;
	return true;
}

static bool is_there(struct gn_storage *s, uint32_t number)
{
	uint32_t was, oldest;

	return read_sector(s, number % s->flash.sectors, &was, &oldest) && was == number;
}

/* Begin another sector, and with it free the oldest if few are left. A sector
 * that does not take what we write is skipped. */
static bool next_sector(struct gn_storage *s)
{
	while (s->oldest < s->newest && !is_there(s, s->oldest)) {
		s->oldest++; /* one that was skipped */
	}

	const uint32_t number = s->newest + 1;
	const uint32_t in_use = number - s->oldest;
	const bool free_one = in_use >= s->flash.sectors - SPARE;
	const uint32_t oldest = s->oldest + free_one;
	uint32_t end = 0;

	if (in_use >= s->flash.sectors) {
		return false; /* too many are broken */
	}
	s->newest = number;
	s->end = GN_SECTOR_SIZE;
	if (!fill_sector(s, number, oldest, free_one ? s->oldest : 0, &end)) {
		return true;
	}
	s->oldest = oldest;
	/* What was copied is here now. */
	for (uint32_t i = SECTOR_HEADER; i < end;) {
		const size_t size = read_record(s, start_of(s, number) + i);

		if (size == 0) {
			return false;
		}
		apply(s, start_of(s, number) + i);
		i += (uint32_t)size;
	}
	s->end = end;
	return true;
}

/* Add the record with `len` bytes of payload in s->out. */
static bool append(struct gn_storage *s, enum record type, size_t len)
{
	const size_t size = finish(s->out, type, len);

	/* Sectors full of what matters can come one after the other. */
	for (uint32_t tries = 0; tries < 3 * s->flash.sectors; tries++) {
		const uint32_t at = start_of(s, s->newest) + s->end;

		if (s->end + size > GN_SECTOR_SIZE) {
			if (!next_sector(s)) {
				return false;
			}
		} else if (program(s, at, s->out, size)) {
			s->end += (uint32_t)size;
			memcpy(s->in, s->out, size);
			apply(s, at);
			return true;
		} else {
			s->end = GN_SECTOR_SIZE;
		}
	}
	return false;
}

static uint8_t *payload(struct gn_storage *s)
{
	return s->out + GN_RECORD_HEADER;
}

static bool store_state(struct gn_storage *s)
{
	make_state(s, s->out);
	return append(s, STATE, STATE_LEN);
}

/* ---------------------------------- setup --------------------------------- */

static bool is_blank(struct gn_storage *s, uint32_t at, uint32_t end)
{
	while (at < end) {
		const size_t part = end - at < sizeof(s->in) ? end - at : sizeof(s->in);

		if (!s->flash.read(s->flash.ctx, at, s->in, part)) {
			return false;
		}
		for (size_t i = 0; i < part; i++) {
			if (s->in[i] != 0xFF) {
				return false;
			}
		}
		at += (uint32_t)part;
	}
	return true;
}

/* Go through all that is stored, oldest first. */
static void each_record(struct gn_storage *s, void (*f)(struct gn_storage *s, uint32_t at))
{
	/* `newest - oldest` is less than the number of sectors. */
	for (uint32_t number = s->oldest; number <= s->newest; number++) {
		const uint32_t start = start_of(s, number);
		uint32_t i = SECTOR_HEADER;
		size_t size;

		if (!is_there(s, number)) {
			continue;
		}
		while ((size = read_record(s, start + i)) != 0) {
			f(s, start + i);
			i += (uint32_t)size;
		}
		s->end = i;
	}
}

bool gn_storage_mount(struct gn_storage *s, const struct gn_flash *flash)
{
	uint8_t probe[4];

	memset(s, 0, sizeof(*s));
	s->flash = *flash;
	s->oldest = 1;
	s->end = GN_SECTOR_SIZE;
	s->seq = 1;
	if (flash->sectors < GN_STORAGE_SECTORS_MIN) {
		return false;
	}
	for (uint32_t place = 0; place < flash->sectors; place++) {
		uint32_t number, oldest;

		if (!flash->read(flash->ctx, place * GN_SECTOR_SIZE, probe, sizeof(probe))) {
			return false;
		}
		if (read_sector(s, place, &number, &oldest) && number > s->newest) {
			s->newest = number;
			s->oldest = oldest;
		}
	}
	if (s->newest == 0) {
		return true;
	}
	each_record(s, apply);
	if (!is_blank(s, start_of(s, s->newest) + s->end, start_of(s, s->newest) + GN_SECTOR_SIZE)) {
		s->end = GN_SECTOR_SIZE; /* a write was cut short */
	}
	return true;
}

bool gn_storage_identity(struct gn_storage *s, struct gn_addr *address, uint8_t seed[GN_SEED_SIZE])
{
	if (!s->identity_at || !read_record(s, s->identity_at)) {
		return false;
	}
	memcpy(address->b, s->in + GN_RECORD_HEADER, GN_ADDR_SIZE);
	memcpy(seed, s->in + GN_RECORD_HEADER + GN_ADDR_SIZE, GN_SEED_SIZE);
	crypto_wipe(s->in, sizeof(s->in));
	return true;
}

bool gn_storage_set_identity(struct gn_storage *s, struct gn_addr address, const uint8_t seed[GN_SEED_SIZE])
{
	bool done;

	memcpy(payload(s), address.b, GN_ADDR_SIZE);
	memcpy(payload(s) + GN_ADDR_SIZE, seed, GN_SEED_SIZE);
	done = append(s, IDENTITY, GN_ADDR_SIZE + GN_SEED_SIZE);
	crypto_wipe(s->out, sizeof(s->out));
	crypto_wipe(s->in, sizeof(s->in));
	return done;
}

size_t gn_storage_links(struct gn_storage *s, struct gn_pairing_link links[GN_MAX_LINKS])
{
	const uint8_t *p = s->in + GN_RECORD_HEADER;
	size_t count;

	if (!s->links_at || !read_record(s, s->links_at)) {
		return 0;
	}
	count = s->in[5] / LINK_LEN;
	count = count < GN_MAX_LINKS ? count : GN_MAX_LINKS;
	for (size_t i = 0; i < count; i++, p += LINK_LEN) {
		memcpy(links[i].address.b, p, GN_ADDR_SIZE);
		memcpy(links[i].key, p + GN_ADDR_SIZE, GN_KEY_SIZE);
		memcpy(links[i].wifi, p + GN_ADDR_SIZE + GN_KEY_SIZE, GN_WIFI_KEY_SIZE);
	}
	crypto_wipe(s->in, sizeof(s->in));
	return count;
}

bool gn_storage_set_links(struct gn_storage *s, const struct gn_pairing_link *links, size_t count)
{
	uint8_t *p = payload(s);
	bool done;

	if (count > GN_MAX_LINKS) {
		return false;
	}
	for (size_t i = 0; i < count; i++, p += LINK_LEN) {
		memcpy(p, links[i].address.b, GN_ADDR_SIZE);
		memcpy(p + GN_ADDR_SIZE, links[i].key, GN_KEY_SIZE);
		memcpy(p + GN_ADDR_SIZE + GN_KEY_SIZE, links[i].wifi, GN_WIFI_KEY_SIZE);
	}
	done = append(s, LINKS, count * LINK_LEN);
	crypto_wipe(s->out, sizeof(s->out));
	crypto_wipe(s->in, sizeof(s->in));
	return done;
}

void gn_storage_load_config(const struct gn_storage *s, struct gn_node_config *cfg)
{
	cfg->seq = s->seq;
	cfg->introduced = s->introduced;
}

/* ---------------------------------- peers --------------------------------- */

static void load_numbers(struct gn_storage *s, uint32_t at)
{
	const uint8_t *p = s->in + GN_RECORD_HEADER;

	(void)at;
	if (s->in[4] == NUMBERS && s->peer[p[0]].at && get32(p + 1) == s->peer[p[0]].generation) {
		for (size_t i = 5; i + 4 <= s->in[5]; i += 4) {
			gn_auth_load_delivered(s->auth, p[0], get32(p + i));
		}
	}
}

void gn_storage_load_auth(struct gn_storage *s, struct gn_auth *a)
{
	const uint32_t end = s->end;

	s->auth = a;
	for (size_t slot = 0; slot < GN_MAX_PEERS; slot++) {
		const uint8_t *p = s->in + GN_RECORD_HEADER + 5;
		struct gn_peer_record rec;

		if (!s->peer[slot].at || !read_record(s, s->peer[slot].at)) {
			continue;
		}
		memcpy(rec.addr.b, p, GN_ADDR_SIZE);
		memcpy(rec.key, p + 4, GN_KEY_SIZE);
		rec.highest = get32(p + 36);
		rec.floor = get32(p + 40);
		rec.mark = get32(p + 44);
		rec.hours = p[48];
		rec.seen = p[49];
		gn_auth_load_peer(a, (uint8_t)slot, &rec);
	}
	each_record(s, load_numbers);
	s->end = end;
	gn_auth_load_week(a, s->week_hours);
}

static size_t begin_peer(struct gn_storage *s, uint8_t slot, uint32_t generation)
{
	payload(s)[0] = slot;
	put32(payload(s) + 1, generation);
	return 5;
}

void gn_storage_store_peer(void *storage, uint8_t slot, const struct gn_peer_record *rec)
{
	struct gn_storage *s = storage;
	const uint32_t generation = s->generation + 1;
	size_t at = 0, len = begin_peer(s, slot, generation);
	uint32_t seq;
	uint8_t *p;

	/* The numbers first. They mean nothing until the record is there, and
	 * the old ones hold until then. */
	s->writing = generation;
	while (gn_auth_delivered(s->auth, slot, &at, &seq)) {
		put32(payload(s) + len, seq);
		len += 4;
		if (len + 4 > 5 + 4 * NUMBERS_IN_RECORD) {
			if (!append(s, NUMBERS, len)) {
				s->writing = 0;
				return;
			}
			len = begin_peer(s, slot, generation);
		}
	}
	if (len == 5 || append(s, NUMBERS, len)) {
		len = begin_peer(s, slot, generation);
		p = payload(s) + len;
		memcpy(p, rec->addr.b, GN_ADDR_SIZE);
		memcpy(p + 4, rec->key, GN_KEY_SIZE);
		p = put32(p + 36, rec->highest);
		p = put32(p, rec->floor);
		p = put32(p, rec->mark);
		p[0] = rec->hours;
		p[1] = rec->seen;
		append(s, PEER, len + 50);
	}
	s->writing = 0;
}

void gn_storage_store_delivered(void *storage, uint8_t slot, uint32_t seq)
{
	struct gn_storage *s = storage;
	const size_t len = begin_peer(s, slot, s->peer[slot].generation);

	put32(payload(s) + len, seq);
	append(s, NUMBERS, len + 4);
}

void gn_storage_store_week(void *storage, uint8_t hours)
{
	struct gn_storage *s = storage;

	s->week_hours = hours;
	s->hours++;
	store_state(s);
}

/* ----------------------------- our own messages --------------------------- */

bool gn_storage_store_seq(void *storage, uint32_t seq)
{
	struct gn_storage *s = storage;

	s->seq = seq;
	return store_state(s);
}

void gn_storage_store_introduced(void *storage)
{
	struct gn_storage *s = storage;

	s->introduced = true;
	store_state(s);
}

bool gn_storage_introduce_again(struct gn_storage *s)
{
	s->introduced = false;
	return store_state(s);
}

bool gn_storage_store(void *storage, const struct gn_message *msg, const uint8_t *text)
{
	struct gn_storage *s = storage;
	uint8_t *p = payload(s);

	memcpy(p, msg->dst.b, GN_ADDR_SIZE);
	p = put32(p + GN_ADDR_SIZE, msg->seq);
	p = put32(p, msg->age);
	*p++ = msg->type;
	*p++ = msg->is_signed;
	if (msg->len) {
		memcpy(p, text, msg->len);
	}
	return append(s, MESSAGE, (size_t)MESSAGE_FIELDS + msg->len) && find(s, msg->seq);
}

bool gn_storage_load(void *storage, uint32_t seq, uint8_t *text)
{
	struct gn_storage *s = storage;
	const struct gn_stored_message *m = find(s, seq);

	if (!m || !read_record(s, m->at)) {
		return false;
	}
	memcpy(text, s->in + GN_RECORD_HEADER + MESSAGE_FIELDS, (size_t)s->in[5] - MESSAGE_FIELDS);
	return true;
}

bool gn_storage_message(struct gn_storage *s, size_t index, struct gn_message *msg, uint8_t *text)
{
	const struct gn_stored_message *m = &s->message[index];
	const uint8_t *p = s->in + GN_RECORD_HEADER;

	if (!m->at || !read_record(s, m->at)) {
		return false;
	}
	memcpy(msg->dst.b, p, GN_ADDR_SIZE);
	msg->seq = m->seq;
	msg->age = m->age;
	msg->type = p[12];
	msg->is_signed = p[13];
	msg->len = (uint8_t)(s->in[5] - MESSAGE_FIELDS);
	if (text) {
		memcpy(text, p + MESSAGE_FIELDS, msg->len);
	}
	return true;
}

void gn_storage_store_age(void *storage, uint32_t seq, uint32_t age)
{
	struct gn_storage *s = storage;

	put32(put32(payload(s), seq), age);
	append(s, AGE, 8);
}

void gn_storage_settled(void *storage, uint32_t seq)
{
	struct gn_storage *s = storage;

	put32(payload(s), seq);
	append(s, SETTLED, 4);
}

void gn_storage_resume(struct gn_storage *s, struct gn_node *n, int64_t now)
{
	uint32_t after = 0;

	for (;;) {
		const struct gn_stored_message *next = NULL;
		struct gn_message msg;

		for (size_t i = 0; i < GN_MAX_OUTBOX; i++) {
			const struct gn_stored_message *m = &s->message[i];

			if (m->at && m->seq > after && (!next || m->seq < next->seq)) {
				next = m;
			}
		}
		if (!next) {
			return;
		}
		after = next->seq;
		if (gn_storage_message(s, (size_t)(next - s->message), &msg, NULL)) {
			gn_node_resume(n, &msg, now);
		}
	}
}

/* --------------------------- messages for the user ------------------------ */

bool gn_storage_keep(struct gn_storage *s, struct gn_kept_message *msg, const uint8_t *text)
{
	uint8_t *p = payload(s);

	if (!free_kept(s)) {
		return false;
	}
	msg->id = s->last_id + 1;
	msg->hour = s->hours;
	p = put32(p, msg->id);
	p = put32(p, msg->hour);
	memcpy(p, msg->src.b, GN_ADDR_SIZE);
	p = put32(p + GN_ADDR_SIZE, msg->seq);
	*p++ = msg->type;
	*p++ = (uint8_t)(msg->trust | (msg->known ? KNOWN : 0));
	if (msg->len) {
		memcpy(p, text, msg->len);
	}
	return append(s, KEPT, (size_t)KEPT_FIELDS + msg->len);
}

bool gn_storage_kept(struct gn_storage *s, uint32_t id, struct gn_kept_message *msg, uint8_t *text)
{
	const struct gn_kept *k = find_kept(s, id);
	const uint8_t *p = s->in + GN_RECORD_HEADER;

	if (!k || !read_record(s, k->at)) {
		return false;
	}
	msg->id = id;
	msg->hour = get32(p + 4);
	msg->src = k->src;
	msg->seq = get32(p + 12);
	msg->type = k->type;
	msg->trust = (enum gn_trust)(p[17] & ~KNOWN);
	msg->known = k->known;
	msg->len = (uint8_t)(s->in[5] - KEPT_FIELDS);
	memcpy(text, p + KEPT_FIELDS, msg->len);
	return true;
}

bool gn_storage_drop(struct gn_storage *s, uint32_t id)
{
	if (!find_kept(s, id)) {
		return false;
	}
	put32(payload(s), id);
	return append(s, DROPPED, 4);
}
