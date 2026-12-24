/* SPDX-License-Identifier: GPL-3.0-only */
/* Random and hostile programs in the Forth VM, under the sanitizers: whatever the
 * source text says, whatever the memory chip returns and whenever the user stops
 * it, nothing outside of the VM is touched and it always comes back. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "forth.h"

#define SIZE (8 * 1024)

static uint32_t state;
static uint8_t chip[SIZE];
static char text[4096];
static size_t length, position;
static unsigned faults; /* one transfer in so many goes wrong, 0: none */
static unsigned sum, outputs;
static struct gn_forth f;

static uint32_t rnd(uint32_t limit)
{
	state = state * 1664525u + 1013904223u;
	return (state >> 8) % limit;
}

static void check(bool ok, const char *what)
{
	if (!ok) {
		printf("%s\n%s\n", what, text);
		abort();
	}
}

static void note(const uint8_t *data, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		sum = (sum * 31 + data[i]) & 0xFFFFFF;
	}
	outputs++;
}

static bool chip_read(void *ctx, uint32_t addr, uint8_t *data)
{
	(void)ctx;
	check(addr % GN_FORTH_LINE == 0 && addr < SIZE, "bad address to read");
	memcpy(data, chip + addr, GN_FORTH_LINE);
	if (faults && !rnd(faults)) {
		data[rnd(GN_FORTH_LINE)] = (uint8_t)rnd(256);
	}
	return !faults || rnd(faults * 8);
}

static bool chip_write(void *ctx, uint32_t addr, const uint8_t *data)
{
	(void)ctx;
	check(addr % GN_FORTH_LINE == 0 && addr < SIZE, "bad address to write");
	memcpy(chip + addr, data, GN_FORTH_LINE);
	return !faults || rnd(faults * 8);
}

static int source(void *ctx)
{
	(void)ctx;
	return position < length ? (uint8_t)text[position++] : -1;
}

static void print(void *ctx, const uint8_t *data, size_t len)
{
	(void)ctx;
	check(len <= GN_FORTH_STRING_MAX, "printed too much");
	note(data, len);
}

static void screen(void *ctx, unsigned x, unsigned y, const uint8_t *data, size_t len)
{
	size_t characters = 0;

	(void)ctx;
	for (size_t i = 0; i < len; i++) {
		characters += !i || (data[i] & 0xC0) != 0x80;
	}
	check(len && y < GN_FORTH_ROWS && x + characters <= GN_FORTH_COLUMNS, "outside of the screen");
	note(data, len);
}

static void clear(void *ctx)
{
	(void)ctx;
}

static int32_t key(void *ctx, bool take)
{
	(void)ctx, (void)take;
	return (int32_t)rnd(300) - 1;
}

static bool transmit(void *ctx, struct gn_addr dst, const uint8_t *data, size_t len)
{
	(void)ctx;
	check(len <= GN_FORTH_MESSAGE_MAX, "message too long");
	if (dst.b[0] == 0xFF && dst.b[1] == 0xFF && dst.b[2] == 0xFF && dst.b[3] == 0xFF) {
		check(len <= GN_FORTH_BROADCAST_MAX || faults, "broadcast too long");
	}
	note(data, len);
	return rnd(4);
}

static bool receive(void *ctx, struct gn_addr *from, uint8_t *data, size_t *len)
{
	(void)ctx;
	if (!data) {
		return rnd(4);
	}
	for (size_t i = 0; i < GN_ADDR_SIZE; i++) {
		from->b[i] = (uint8_t)rnd(256);
	}
	*len = rnd(3) ? rnd(8) : rnd(GN_FORTH_STRING_MAX + 1);
	for (size_t i = 0; i < *len; i++) {
		data[i] = (uint8_t)(rnd(2) ? rnd(256) : 'a');
	}
	return true;
}

static bool file_name(const struct gn_app_name *file)
{
	struct gn_app_name name;

	return gn_app_unwrap(&name, file->c, sizeof(file->c));
}

static int32_t lines(void *ctx, const struct gn_app_name *file)
{
	(void)ctx;
	check(file_name(file), "name of a file");
	return rnd(20) ? (int32_t)rnd(4) : -1;
}

static bool get_line(void *ctx, const struct gn_app_name *file, uint32_t line, uint8_t *data, size_t *len)
{
	struct gn_addr from;

	check(file_name(file) && line < 4, "line to read");
	return receive(ctx, &from, data, len) && rnd(20);
}

static bool put_line(void *ctx, const struct gn_app_name *file, uint32_t line, const uint8_t *data, size_t len)
{
	(void)ctx;
	check(file_name(file) && line < 5 && len <= GN_FORTH_STRING_MAX, "line to write");
	note(data, len);
	return rnd(20);
}

static bool erase(void *ctx, const struct gn_app_name *file)
{
	(void)ctx;
	return file_name(file) && rnd(20);
}

static const char *const words[] = {
	":", ":", ":", ";", ";", ";", "A", "A", "B", "C", "DUP", "VARIABLE", "CONSTANT", "IF", "ELSE", "THEN", "BEGIN",
	"UNTIL", "WHILE", "REPEAT", "AGAIN", "DO", "LOOP", "+", "-", "*", "/", "MOD", "=", "<>", "<", ">", "AND",
	"INVERT", "NEGATE", "DROP", "SWAP", "OVER", "ROT", "@", "!", "ALLOT", "I", ".", "EMIT", "CR", "WRITE", "PAGE",
	"KEY", "KEY?", "BROADCAST", "WAIT", "SEND-MSG", "0", "1", "1", "2", "-1", "7", "100", "2147483647",
	"-2147483648", "S\" text\"", "S\" 1.2.3.4\"", "S\" \xC4\xB1\xE2\x95\x94\"", ".\" out\"", "( x )", "\\ y\n",
	"(", "\"", "S\"", "\x80\xBF", "2 0 DO", "3 BEGIN", "JOIN", "JOIN", "PART", "0 3 PART", "POSITION", ">TEXT", ">CHAR", ">NUMBER", "S\" F\"", "S\" F\"",
	"S\" F\" LINES", "0 S\" F\" GET-LINE", "S\" x\" 0 S\" F\" PUT-LINE", "S\" F\" ERASE", "LINES", "GET-LINE",
	"PUT-LINE", "ERASE", ": GROW S\" ab\" 9 0 DO DUP JOIN LOOP ; GROW", ": WEAR 1100 0 DO S\" F\" ERASE LOOP ; WEAR",
	"GET-MSG", "GET-MSG", "MSG?", "LENGTH", "CHAR-AT", "GET-MSG DROP A !", ": MANY 40 0 DO GET-MSG A ! A 1 + ! LOOP ; MANY",
	": HOARD 60 0 DO GET-MSG DROP LOOP ; HOARD", "VARIABLE A 5 ALLOT", "S\" hello\" S\" 1.2.3.4\" SEND-MSG", "BROADCAST BROADCAST SEND-MSG", "LONG BROADCAST SEND-MSG",
	": SENDS 7 0 DO S\" x\" S\" 1.2.3.4\" SEND-MSG LOOP ; SENDS",
	"S\" 0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
	"01234567890123456789012345678901234567890123456789\" CONSTANT LONG",
	"1 - DUP 0 = UNTIL",
};

static void write_text(void)
{
	length = position = 0;
	if (!rnd(8)) { /* any bytes */
		length = rnd(sizeof(text));
		for (size_t i = 0; i < length; i++) {
			text[i] = (char)(rnd(3) ? 32 + rnd(96) : rnd(256));
		}
		return;
	}
	for (unsigned n = 1 + rnd(300); n--;) {
		const char *w = words[rnd(sizeof(words) / sizeof(words[0]))];
		size_t len = strlen(w);

		if (length + len + 1 >= sizeof(text)) {
			break;
		}
		memcpy(text + length, w, len);
		length += len;
		text[length++] = ' ';
	}
	text[length] = 0;
}

int main(void)
{
	struct gn_forth_host host = {0, chip_read, chip_write, source, print, screen, clear, key, transmit, receive, 0, lines, get_line, put_line, erase, true};
	unsigned count[GN_FORTH_FAILED + 1] = {0}, errors[GN_FORTH_NO_BROADCAST + 1] = {0};

	state = 1;
	for (unsigned round = 0; round < 6000; round++) {
		int64_t now = 0;

		faults = round % 3 ? 0 : 1 + rnd(200);
		for (size_t i = 0; i < SIZE; i++) {
			chip[i] = (uint8_t)rnd(256);
		}
		host.may_broadcast = rnd(2);
		gn_forth_init(&f, &host, rnd(4) ? SIZE : 512);
		for (unsigned part = 0; part < 6; part++) {
			write_text();
			for (unsigned calls = 0; calls < 200; calls++) {
				enum gn_forth_status s = gn_forth_run(&f, now, 1 + rnd(20));

				count[s]++;
				if (s == GN_FORTH_FAILED) {
					errors[f.error]++;
					check(f.error != GN_FORTH_MEMORY || faults, "fault without one");
					check(*gn_forth_error_text(f.error) != '?' && strlen(f.token) <= GN_FORTH_NAME_MAX, "error");
				}
				if (s == GN_FORTH_DONE) {
					break;
				}
				now = s == GN_FORTH_WAITING ? f.wait_until : now + 1;
			}
			gn_forth_stop(&f); /* perhaps in the middle of something */
			check(gn_forth_run(&f, now, 0) == GN_FORTH_BUSY, "does not stop");
		}
	}
	printf("forth:");
	for (size_t i = 0; i <= GN_FORTH_FAILED; i++) {
		printf(" %u", count[i]);
		check(count[i], "a status that never came");
	}
	printf(", errors:");
	for (size_t i = 1; i <= GN_FORTH_NO_BROADCAST; i++) {
		printf(" %u", errors[i]);
		check(errors[i], "an error that never came");
	}
	printf(", %u outputs, %u\n", outputs, sum);
	return 0;
}
