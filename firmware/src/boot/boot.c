/* SPDX-License-Identifier: GPL-3.0-only */
#include "boot.h"

#include <string.h>

#include "monocypher-ed25519.h"

enum { SIGNATURE = 64, MAGIC = 64, SIZE = 68, VERSION = 72, START = 76, CRC = 124 };
enum { SECONDS = 1000, MOST_TRIES = 3 };

struct boot {
	const struct gn_boot_host *host;
	struct gn_card card;
	crypto_sha512_ctx hash;
	uint8_t first[GN_BOOT_PAGE]; /* the first page, which is written last */
	uint8_t page[GN_BOOT_PAGE];
};

static uint32_t number(const uint8_t *p)
{
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static bool is_head(const struct gn_boot_host *host, const uint8_t *head)
{
	const uint32_t size = number(head + SIZE), start = number(head + START) - host->address;

	return !memcmp(head + MAGIC, "GNT1", 4) && size > GN_BOOT_HEAD && size <= host->room && start >= GN_BOOT_HEAD &&
	       start < size && !(start & 1);
}

static uint32_t crc32(uint32_t crc, const uint8_t *p, uint32_t len)
{
	static const uint32_t part[16] = {
		0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
		0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
	};

	while (len--) {
		crc ^= *p++;
		crc = crc >> 4 ^ part[crc & 15];
		crc = crc >> 4 ^ part[crc & 15];
	}
	return crc;
}

/* Is all of it there? Who made it was checked before it was written. */
static bool is_whole(const struct gn_boot_host *host)
{
	const uint8_t *p = host->flash;
	uint32_t crc;

	if (!is_head(host, p)) {
		return false;
	}
	crc = crc32(UINT32_MAX, p + SIGNATURE, CRC - SIGNATURE);
	return ~crc32(crc, p + GN_BOOT_HEAD, number(p + SIZE) - GN_BOOT_HEAD) == number(p + CRC);
}

/* Ed25519 needs the hash of the first half of the signature, the key and the message. That is
 * crypto_ed25519_check(), but in pieces. */
static void hash_first(struct boot *b)
{
	crypto_sha512_init(&b->hash);
	crypto_sha512_update(&b->hash, b->first, 32);
	crypto_sha512_update(&b->hash, b->host->key, 32);
}

static bool is_genuine(struct boot *b)
{
	uint8_t hash[64], h[32];

	crypto_sha512_final(&b->hash, hash);
	crypto_eddsa_reduce(h, hash);
	return !crypto_eddsa_check_equation(b->first, b->host->key, h);
}

/* The part of the page at `at` that belongs to it. */
static uint32_t part(uint32_t size, uint32_t at)
{
	return size - at < GN_BOOT_PAGE ? size - at : GN_BOOT_PAGE;
}

/* What comes after the end is 0xFF, as in the flash. */
static bool read_page(struct boot *b, uint32_t at, uint32_t size, uint8_t *page)
{
	const uint32_t len = part(size, at);

	memset(page, 0xFF, GN_BOOT_PAGE);
	for (uint32_t i = 0; i < len; i += GN_SECTOR) {
		if (!gn_card_read(&b->card, (at + i) / GN_SECTOR, page + i)) {
			return false;
		}
	}
	memset(page + len, 0xFF, GN_BOOT_PAGE - len);
	return true;
}

static void say(struct boot *b, const char *what, const char *more)
{
	b->host->say(b->host->ctx, 0, what);
	b->host->say(b->host->ctx, 1, more);
	b->host->say(b->host->ctx, 2, "");
}

static void wait(struct boot *b, unsigned ms)
{
	while (ms--) {
		b->host->card.wait_ms(b->host->card.ctx);
	}
}

static char *digits(char *p, unsigned n)
{
	if (n > 9) {
		p = digits(p, n / 10);
	}
	*p = (char)('0' + n % 10);
	return p + 1;
}

static void say_version(struct boot *b, uint32_t version)
{
	char text[32] = "Installing version ";
	char *p = text + strlen(text);

	p = digits(p, version >> 16 & 0xFFF);
	*p++ = '.';
	p = digits(p, version >> 8 & 0xFF);
	*p++ = '.';
	p = digits(p, version & 0xFF);
	*p = 0;
	say(b, text, "Do not switch off, and leave the card in.");
}

static void say_percent(struct boot *b, uint32_t n)
{
	char text[8];
	char *p = digits(text, n);

	memcpy(p, " %", 3);
	b->host->say(b->host->ctx, 2, text);
}

enum found { NOTHING, NOT_GENUINE, GENUINE };

/* Leaves the first page of a new one in `first`. */
static enum found look(struct boot *b, bool whole)
{
	const struct gn_boot_host *host = b->host;
	uint32_t length, size;

	if (!gn_card_open(&b->card, &host->card, &length)) {
		return NOTHING;
	}
	if (!read_page(b, 0, length, b->first)) {
		return NOTHING;
	}
	size = number(b->first + SIZE);
	if (!is_head(host, b->first) || size != length) {
		return NOT_GENUINE;
	}
	if (whole && number(b->first + VERSION) <= number(host->flash + VERSION)) {
		return NOTHING;
	}
	hash_first(b);
	crypto_sha512_update(&b->hash, b->first + SIGNATURE, part(size, 0) - SIGNATURE);
	for (uint32_t at = GN_BOOT_PAGE; at < size; at += GN_BOOT_PAGE) {
		if (!read_page(b, at, size, b->page)) {
			return NOTHING;
		}
		crypto_sha512_update(&b->hash, b->page, part(size, at));
	}
	return is_genuine(b) ? GENUINE : NOT_GENUINE;
}

static bool write_page(struct boot *b, uint32_t at, const uint8_t *page)
{
	b->host->program(b->host->ctx, at, page);
	return !memcmp(b->host->flash + at, page, GN_BOOT_PAGE);
}

enum written { WRITTEN, CARD_FAILED, FLASH_FAILED };

static enum written install(struct boot *b)
{
	const struct gn_boot_host *host = b->host;
	const uint32_t size = number(b->first + SIZE);

	say_version(b, number(b->first + VERSION));
	host->erase(host->ctx, 0);
	for (uint32_t at = GN_BOOT_PAGE; at < size; at += GN_BOOT_PAGE) {
		say_percent(b, at * 100 / size);
		if (!read_page(b, at, size, b->page)) {
			return CARD_FAILED;
		}
		host->erase(host->ctx, at);
		if (!write_page(b, at, b->page)) {
			return FLASH_FAILED;
		}
	}
	/* The card may have given us something else than when it was checked. */
	hash_first(b);
	crypto_sha512_update(&b->hash, b->first + SIGNATURE, part(size, 0) - SIGNATURE);
	if (size > GN_BOOT_PAGE) {
		crypto_sha512_update(&b->hash, host->flash + GN_BOOT_PAGE, size - GN_BOOT_PAGE);
	}
	if (!is_genuine(b)) {
		return CARD_FAILED;
	}
	return write_page(b, 0, b->first) ? WRITTEN : FLASH_FAILED;
}

uint32_t gn_boot(const struct gn_boot_host *host)
{
	static struct boot b;
	unsigned failed = 0;

	b.host = host;
	for (;;) {
		const bool whole = is_whole(host);

		if (failed == MOST_TRIES) {
			if (whole) { /* nothing could be changed at all, or only bits that do not matter */
				return number(host->flash + START);
			}
			say(&b, "The processor's memory is worn out or broken.", "The firmware cannot be installed.");
			for (;;) {
				wait(&b, SECONDS);
			}
		}
		switch (look(&b, whole)) {
		case GENUINE:
			failed += install(&b) == FLASH_FAILED;
			continue;
		case NOT_GENUINE:
			say(&b, "gridnet.bin is damaged or not genuine.", "It has not been installed.");
			wait(&b, 5 * SECONDS);
			break;
		case NOTHING:
		default:
			break;
		}
		if (whole) {
			return number(host->flash + START);
		}
		say(&b, "There is no complete firmware.", "Put in a card (FAT32) with gridnet.bin.");
		wait(&b, SECONDS);
	}
}
