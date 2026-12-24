/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The memory, from the bottom: the broadcast address as a string, then whatever
 * is compiled, in order: names, code and strings. From the top down: variables,
 * 5 bytes each, number 0 at the very top. Above them is an eighth of the memory for
 * texts from messages, from files and put together, each in lines of its own. When it is full, those that are
 * neither on the stack nor in a variable make room.
 *
 * A name, at a multiple of 4 (numbers are little-endian):
 *     next in its bucket / 4 (2) | what it is (1) | is its value a string (1) |
 *     value (4) | length (1) | characters
 * There is one for each name, so a call finds the definition that is valid when it
 * runs: a word can be used before it is defined, and defined anew.
 *
 * Code is one byte for each built-in word, or one of the instructions below.
 */
#include "forth.h"

#include <string.h>

enum {
	/* These mean something to the compiler only. */
	NONE,
	COLON,
	VARIABLE,
	CONSTANT,
	IF,
	ELSE,
	THEN,
	BEGIN,
	UNTIL,
	WHILE,
	REPEAT,
	AGAIN,
	DO,
	LOOP,
	SEMICOLON,
	/* Built-in words, which are their own instruction. */
	PLUS,
	MINUS,
	TIMES,
	DIVIDE,
	MOD,
	EQUAL,
	UNEQUAL,
	LESS,
	MORE,
	AT_MOST,
	AT_LEAST,
	AND,
	OR,
	XOR,
	INVERT,
	NEGATE,
	DUP,
	DROP,
	SWAP,
	OVER,
	ROT,
	FETCH,
	STORE,
	ALLOT,
	INDEX,
	PRINT,
	EMIT,
	CR,
	WRITE,
	PAGE,
	KEY,
	HAS_KEY,
	BROADCAST,
	WAIT,
	SEND,
	GET_MESSAGE,
	HAS_MESSAGE,
	LENGTH,
	CHAR_AT,
	JOIN,
	PART,
	POSITION,
	TO_TEXT,
	TO_CHARACTER,
	TO_NUMBER,
	LINES,
	GET_LINE,
	PUT_LINE,
	ERASE,
	WORDS, /* at most 64, for `replaced` */
	/* Instructions, with what follows them. */
	RETURN = 0x80,
	BYTE,        /* a number (1), signed */
	NUMBER,      /* a number (4) */
	STRING,      /* length (1), characters */
	SAY,         /* the same: print it */
	CALL,        /* address of the name / 4 (2) */
	JUMP,        /* address (3) */
	JUMP_IF_NOT, /* address (3) */
	ENTER,       /* DO: address behind the loop (3) */
	NEXT,        /* LOOP: address of the body (3) */
};

static const char names[WORDS][10] = {
	"", ":", "VARIABLE", "CONSTANT", "IF", "ELSE", "THEN", "BEGIN", "UNTIL", "WHILE", "REPEAT", "AGAIN",
	"DO", "LOOP", ";", "+", "-", "*", "/", "MOD", "=", "<>", "<", ">", "<=", ">=", "AND", "OR", "XOR",
	"INVERT", "NEGATE", "DUP", "DROP", "SWAP", "OVER", "ROT", "@", "!", "ALLOT", "I", ".", "EMIT", "CR",
	"WRITE", "PAGE", "KEY", "KEY?", "BROADCAST", "WAIT", "SEND-MSG",
	"GET-MSG", "MSG?", "LENGTH", "CHAR-AT", "JOIN", "PART", "POSITION", ">TEXT", ">CHAR", ">NUMBER",
	"LINES", "GET-LINE", "PUT-LINE", "ERASE",
};

enum { UNDEFINED, WORD, VALUE }; /* what a name is */
enum { NAME_KIND = 2, NAME_IS_STRING = 3, NAME_VALUE = 4, NAME_LENGTH = 8, NAME_TEXT = 9 };
enum { CELL = 5 };
enum { NOTHING = -2 }; /* pushed back */

static const char everybody[] = "FF.FF.FF.FF";

static void fail(struct gn_forth *f, enum gn_forth_error error)
{
	if (!f->error) {
		f->error = error;
	}
}

/* --- Memory ------------------------------------------------------------- */

/* What takes the time while a program runs, so without any detour. */
static uint8_t *at(struct gn_forth *f, uint32_t addr, bool change)
{
	uint32_t line = addr / GN_FORTH_LINE, i = line % GN_FORTH_LINES;
	uint16_t bit = (uint16_t)(1u << i);

	if (f->tag[i] == line + 1) {
		if (change) {
			f->dirty |= bit;
		}
		return &f->cache[i][addr % GN_FORTH_LINE];
	}
	if (addr >= f->size) { /* only if the chip has returned something else than was written */
		fail(f, GN_FORTH_MEMORY);
		addr = line = i = 0;
		bit = 1;
	}
	if (f->tag[i] != line + 1) {
		if (f->tag[i] && f->dirty & bit &&
		    !f->host.write(f->host.ctx, (f->tag[i] - 1u) * GN_FORTH_LINE, f->cache[i])) {
			fail(f, GN_FORTH_MEMORY);
		}
		f->dirty &= (uint16_t)~bit;
		f->tag[i] = (uint16_t)(line + 1);
		if (!f->host.read(f->host.ctx, line * GN_FORTH_LINE, f->cache[i])) {
			fail(f, GN_FORTH_MEMORY);
			f->tag[i] = 0;
		}
	}
	if (change) {
		f->dirty |= bit;
	}
	return &f->cache[i][addr % GN_FORTH_LINE];
}

static uint32_t get(struct gn_forth *f, uint32_t addr, unsigned bytes)
{
	uint32_t v = 0;

	for (unsigned i = 0; i < bytes; i++) {
		v |= (uint32_t)*at(f, addr + i, false) << 8 * i;
	}
	return v;
}

static void put(struct gn_forth *f, uint32_t addr, uint32_t v, unsigned bytes)
{
	for (unsigned i = 0; i < bytes; i++) {
		*at(f, addr + i, true) = (uint8_t)(v >> 8 * i);
	}
}

static uint32_t top(const struct gn_forth *f)
{
	return f->texts - CELL * f->cells;
}

static void add(struct gn_forth *f, uint32_t v, unsigned bytes)
{
	if (bytes > top(f) - f->here) {
		fail(f, GN_FORTH_NO_ROOM);
		return;
	}
	put(f, f->here, v, bytes);
	f->here += bytes;
}

static void add_text(struct gn_forth *f, const uint8_t *text, size_t len)
{
	add(f, (uint32_t)len, 1);
	for (size_t i = 0; i < len && !f->error; i++) {
		add(f, text[i], 1);
	}
}

/* Fetch the string at `addr` to f->text. */
static size_t fetch(struct gn_forth *f, uint32_t addr)
{
	size_t len = get(f, addr, 1);

	for (size_t i = 0; i < len; i++) {
		f->text[i] = *at(f, addr + 1 + (uint32_t)i, false);
	}
	return len;
}

/* --- Stack -------------------------------------------------------------- */

static void push(struct gn_forth *f, int32_t v, bool is_string)
{
	uint8_t bit = (uint8_t)(1u << f->depth % 8);

	if (f->depth == GN_FORTH_STACK) {
		fail(f, GN_FORTH_OVERFLOW);
	}
	if (f->error) {
		return;
	}
	f->stack[f->depth] = v;
	if (is_string) {
		f->is_string[f->depth / 8] |= bit;
	} else {
		f->is_string[f->depth / 8] &= (uint8_t)~bit;
	}
	f->depth++;
}

static int32_t pop(struct gn_forth *f, bool *is_string)
{
	*is_string = false;
	if (!f->depth) {
		fail(f, GN_FORTH_UNDERFLOW);
		return 0;
	}
	f->depth--;
	*is_string = f->is_string[f->depth / 8] >> f->depth % 8 & 1;
	return f->stack[f->depth];
}

static int32_t pop_number(struct gn_forth *f)
{
	bool is_string;
	int32_t v = pop(f, &is_string);

	if (is_string) {
		fail(f, GN_FORTH_WRONG_TYPE);
	}
	return v;
}

static uint32_t pop_string(struct gn_forth *f)
{
	bool is_string;
	int32_t v = pop(f, &is_string);

	if (!is_string) {
		fail(f, GN_FORTH_WRONG_TYPE);
		return 0;
	}
	return (uint32_t)v;
}

/* --- Texts from elsewhere ------------------------------------------------ */

static uint32_t lines_of(size_t len)
{
	return (uint32_t)(len + 1 + GN_FORTH_LINE - 1) / GN_FORTH_LINE;
}

static void use(struct gn_forth *f, uint32_t first, uint32_t count)
{
	uint32_t all = (f->size - f->texts) / GN_FORTH_LINE;

	for (uint32_t i = first; i < first + count && i < all; i++) {
		f->used[i / 8] |= (uint8_t)(1u << i % 8);
	}
}

static void keep(struct gn_forth *f, uint32_t string)
{
	if (string >= f->texts && string < f->size) {
		use(f, (string - f->texts) / GN_FORTH_LINE, lines_of(get(f, string, 1)));
	}
}

static void collect(struct gn_forth *f)
{
	memset(f->used, 0, sizeof(f->used));
	for (unsigned i = 0; i < f->depth; i++) {
		if (f->is_string[i / 8] >> i % 8 & 1) {
			keep(f, (uint32_t)f->stack[i]);
		}
	}
	for (uint32_t a = top(f); a < f->texts; a += CELL) {
		if (*at(f, a + 4, false)) {
			keep(f, get(f, a, 4));
		}
	}
}

/* Where there is room for `count` lines, or 0. */
static uint32_t find_room(const struct gn_forth *f, uint32_t count)
{
	uint32_t all = (f->size - f->texts) / GN_FORTH_LINE, free = 0;

	for (uint32_t i = 0; i < all; i++) {
		free = f->used[i / 8] >> i % 8 & 1 ? 0 : free + 1;
		if (free == count) {
			return f->texts + (i + 1 - count) * GN_FORTH_LINE;
		}
	}
	return 0;
}

/* So that the next push_text() of that many lines in all cannot fail. */
static void make_room(struct gn_forth *f, uint32_t lines)
{
	if (f->error || find_room(f, lines)) {
		return;
	}
	collect(f);
	if (!find_room(f, lines)) {
		fail(f, GN_FORTH_NO_ROOM);
	}
}

static void push_text(struct gn_forth *f, const uint8_t *text, size_t len)
{
	uint32_t a;

	make_room(f, lines_of(len));
	a = find_room(f, lines_of(len));
	if (f->error) {
		return;
	}
	use(f, (a - f->texts) / GN_FORTH_LINE, lines_of(len));
	*at(f, a, true) = (uint8_t)len;
	for (size_t i = 0; i < len; i++) {
		*at(f, a + 1 + (uint32_t)i, true) = text[i];
	}
	push(f, (int32_t)a, true);
}

/* --- Names -------------------------------------------------------------- */

static uint16_t *bucket(struct gn_forth *f, const char *name)
{
	unsigned h = 0;

	while (*name) {
		h = h * 31 + (uint8_t)*name++;
	}
	return &f->bucket[h % GN_FORTH_BUCKETS];
}

/* 0 if there is none. */
static uint32_t find(struct gn_forth *f, const char *name)
{
	uint32_t e = *bucket(f, name) * 4u, last = f->size;

	/* A name is always newer than the next one. */
	while (e && e < last && !f->error) {
		size_t len = get(f, e + NAME_LENGTH, 1), i = 0;

		if (len == strlen(name)) {
			while (i < len && *at(f, e + NAME_TEXT + (uint32_t)i, false) == (uint8_t)name[i]) {
				i++;
			}
			if (i == len) {
				return e;
			}
		}
		last = e;
		e = get(f, e, 2) * 4;
	}
	return 0;
}

static uint32_t find_or_add(struct gn_forth *f, const char *name)
{
	uint32_t e = find(f, name);
	uint16_t *b = bucket(f, name);

	if (e || f->error) {
		return e;
	}
	while (f->here % 4 && !f->error) {
		add(f, 0, 1);
	}
	e = f->here;
	add(f, *b, 2);
	add(f, UNDEFINED, 2);
	add(f, 0, 4);
	add_text(f, (const uint8_t *)name, strlen(name));
	if (!f->error) {
		*b = (uint16_t)(e / 4);
	}
	return e;
}

static unsigned built_in(const char *name)
{
	for (unsigned i = COLON; i < WORDS; i++) {
		if (!strcmp(names[i], name)) {
			return i;
		}
	}
	return NONE;
}

static void define(struct gn_forth *f, uint32_t e, unsigned kind, int32_t value, bool is_string)
{
	unsigned op;

	if (f->error) {
		return;
	}
	fetch(f, e + NAME_LENGTH);
	f->text[GN_FORTH_NAME_MAX] = 0;
	f->text[get(f, e + NAME_LENGTH, 1) & GN_FORTH_NAME_MAX] = 0;
	op = built_in((const char *)f->text);
	if (op) {
		f->replaced |= 1ull << op;
	}
	put(f, e + NAME_KIND, kind, 1);
	put(f, e + NAME_IS_STRING, is_string, 1);
	put(f, e + NAME_VALUE, (uint32_t)value, 4);
}

/* Forget everything from `from` on. Newer names are in front of older ones. */
static void forget(struct gn_forth *f, uint32_t from)
{
	for (size_t i = 0; i < GN_FORTH_BUCKETS; i++) {
		uint32_t e = f->bucket[i] * 4u;

		while (e >= from) {
			uint32_t next = get(f, e, 2) * 4;

			e = next < e ? next : 0;
		}
		f->bucket[i] = (uint16_t)(e / 4);
	}
	f->here = from;
}

/* --- Words -------------------------------------------------------------- */

static int32_t floor_divide(int32_t a, int32_t b, bool rest)
{
	int64_t q = (int64_t)a / b, r = (int64_t)a % b;

	if (r && (r < 0) != (b < 0)) {
		q--;
		r += b;
	}
	return (int32_t)(uint32_t)(rest ? r : q);
}

static void calculate(struct gn_forth *f, unsigned op)
{
	int32_t b = pop_number(f), a = pop_number(f), v = 0;
	uint32_t ua = (uint32_t)a, ub = (uint32_t)b;

	switch (op) {
	case PLUS: v = (int32_t)(ua + ub); break;
	case MINUS: v = (int32_t)(ua - ub); break;
	case TIMES: v = (int32_t)(ua * ub); break;
	case DIVIDE:
	case MOD:
		if (!b) {
			fail(f, GN_FORTH_DIVISION);
			return;
		}
		v = floor_divide(a, b, op == MOD);
		break;
	case LESS: v = -(a < b); break;
	case MORE: v = -(a > b); break;
	case AT_MOST: v = -(a <= b); break;
	case AT_LEAST: v = -(a >= b); break;
	case AND: v = a & b; break;
	case OR: v = a | b; break;
	case XOR: v = a ^ b; break;
	default: break;
	}
	push(f, v, false);
}

static void compare(struct gn_forth *f, bool wanted)
{
	bool string_a, string_b, same;
	int32_t b = pop(f, &string_b), a = pop(f, &string_a);

	if (f->error) {
		return;
	}
	same = string_a == string_b && a == b;
	if (string_a && string_b && !same) {
		uint32_t len = get(f, (uint32_t)a, 1), i = 0;

		while (i <= len && get(f, (uint32_t)a + i, 1) == get(f, (uint32_t)b + i, 1)) {
			i++;
		}
		same = i > len;
	}
	push(f, -(same == wanted), false);
}

/* The address of a variable, or 0. */
static uint32_t cell(struct gn_forth *f)
{
	int32_t i = pop_number(f);

	if (!f->error && (i < 0 || (uint32_t)i >= f->cells)) {
		fail(f, GN_FORTH_BAD_ADDRESS);
	}
	return f->error ? 0 : f->texts - CELL * ((uint32_t)i + 1);
}

static void allot(struct gn_forth *f, int32_t n)
{
	if (n < 0) {
		fail(f, GN_FORTH_BAD_VALUE);
	} else if ((uint32_t)n > (top(f) - f->here) / CELL) {
		fail(f, GN_FORTH_NO_ROOM);
	}
	if (f->error) {
		return;
	}
	for (uint32_t end = top(f), a = end - CELL * (uint32_t)n; a < end; a++) {
		*at(f, a, true) = 0;
	}
	f->cells += (uint32_t)n;
}

/* The character `c` in UTF-8, 0 if there is none. */
static size_t encode(int32_t c, uint8_t out[4])
{
	uint32_t u = (uint32_t)c;

	if (u < 0x80) {
		out[0] = (uint8_t)u;
		return 1;
	}
	if (u < 0x800) {
		out[0] = (uint8_t)(0xC0 | u >> 6);
		out[1] = (uint8_t)(0x80 | (u & 0x3F));
		return 2;
	}
	if (u > 0x10FFFF || (u >= 0xD800 && u < 0xE000)) {
		return 0;
	}
	if (u < 0x10000) {
		out[0] = (uint8_t)(0xE0 | u >> 12);
		out[1] = (uint8_t)(0x80 | (u >> 6 & 0x3F));
		out[2] = (uint8_t)(0x80 | (u & 0x3F));
		return 3;
	}
	out[0] = (uint8_t)(0xF0 | u >> 18);
	out[1] = (uint8_t)(0x80 | (u >> 12 & 0x3F));
	out[2] = (uint8_t)(0x80 | (u >> 6 & 0x3F));
	out[3] = (uint8_t)(0x80 | (u & 0x3F));
	return 4;
}

/* The character at the beginning of `text`, and its size. Whatever is not one
 * counts as a question mark for each byte. */
static int32_t decode(const uint8_t *text, size_t len, size_t *size)
{
	uint8_t again[4];
	size_t n = text[0] < 0x80 ? 1 : text[0] >= 0xF0 ? 4 : text[0] >= 0xE0 ? 3 : 2;
	uint32_t c = n == 1 ? text[0] : text[0] & (0x7Fu >> n);

	*size = 1;
	if (n > len) {
		return '?';
	}
	for (size_t i = 1; i < n; i++) {
		c = c << 6 | (text[i] & 0x3F);
	}
	/* One way to write each character, and only the right one. */
	if (encode((int32_t)c, again) != n || memcmp(again, text, n)) {
		return '?';
	}
	*size = n;
	return (int32_t)c;
}

enum { DIGITS = 11 };

/* Written to the end of `digits`; returns where it begins. */
static size_t format(int32_t v, uint8_t digits[DIGITS])
{
	uint32_t u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
	size_t i = DIGITS;

	do {
		digits[--i] = (uint8_t)('0' + u % 10);
		u /= 10;
	} while (u);
	if (v < 0) {
		digits[--i] = '-';
	}
	return i;
}

static void print(struct gn_forth *f)
{
	bool is_string;
	int32_t v = pop(f, &is_string);
	uint8_t digits[DIGITS];
	size_t len, i;

	if (f->error) {
		return;
	}
	if (is_string) {
		len = fetch(f, (uint32_t)v);
		if (!f->error) {
			f->host.print(f->host.ctx, f->text, len);
		}
		return;
	}
	i = format(v, digits);
	f->host.print(f->host.ctx, digits + i, sizeof(digits) - i);
}

/* What is outside of the screen is left out. */
static void write(struct gn_forth *f)
{
	uint32_t s = pop_string(f);
	int32_t y = pop_number(f), x = pop_number(f);
	size_t len = f->error ? 0 : fetch(f, s), from = len, to = len;
	int64_t column = x;

	if (f->error || y < 0 || y >= GN_FORTH_ROWS) {
		return;
	}
	for (size_t i = 0; i < len; i++) {
		if ((f->text[i] & 0xC0) == 0x80 && i) {
			continue; /* belongs to the character before */
		}
		if (column >= 0 && from == len) {
			from = i;
			x = (int32_t)(column < GN_FORTH_COLUMNS ? column : GN_FORTH_COLUMNS);
		}
		if (column >= GN_FORTH_COLUMNS) {
			to = i;
			break;
		}
		column++;
	}
	if (from < to) {
		f->host.screen(f->host.ctx, (unsigned)x, (unsigned)y, f->text + from, to - from);
	}
}

static bool parse_address(const uint8_t *text, size_t len, struct gn_addr *addr)
{
	size_t i = 0;

	for (size_t part = 0; part < GN_ADDR_SIZE; part++) {
		unsigned v = 0;
		size_t digits = 0;

		if (part && (i == len || text[i++] != '.')) {
			return false;
		}
		for (; i < len && text[i] >= '0' && text[i] <= '9' && digits < 3; digits++) {
			v = v * 10 + text[i++] - '0';
		}
		if (!digits || v > 255) {
			return false;
		}
		addr->b[part] = (uint8_t)v;
	}
	return i == len;
}

static void send(struct gn_forth *f)
{
	struct gn_addr dst = {{0xFF, 0xFF, 0xFF, 0xFF}};
	uint8_t before = f->depth;
	bool is_string, broadcast;
	uint32_t where = pop_string(f);
	int32_t what = pop(f, &is_string);
	size_t len;

	if (f->error) {
		return;
	}
	len = fetch(f, where);
	broadcast = len == sizeof(everybody) - 1 && !memcmp(f->text, everybody, len);
	if (!broadcast && !parse_address(f->text, len, &dst)) {
		fail(f, GN_FORTH_BAD_VALUE);
		return;
	}
	len = is_string ? fetch(f, (uint32_t)what) : encode(what, f->text);
	if (!len && !is_string) {
		fail(f, GN_FORTH_BAD_VALUE);
	} else if (len > (broadcast ? GN_FORTH_BROADCAST_MAX : GN_FORTH_MESSAGE_MAX)) {
		fail(f, GN_FORTH_MESSAGE_SIZE);
	} else if (broadcast && !f->host.may_broadcast) {
		fail(f, GN_FORTH_NO_BROADCAST);
	}
	if (f->error) {
		return;
	}
	if (f->sent == GN_FORTH_RATE && f->sent_at[0] > f->now - 1000) {
		/* Not an error: otherwise six messages at once would be enough to end
		 * an application that answers them. */
		f->wait_until = f->sent_at[0] + 1000;
		f->depth = before;
		f->blocked = SEND;
		return;
	}
	if (!f->host.send(f->host.ctx, dst, f->text, len)) {
		f->depth = before;
		f->blocked = SEND;
		return;
	}
	if (f->sent == GN_FORTH_RATE) {
		memmove(f->sent_at, f->sent_at + 1, sizeof(f->sent_at) - sizeof(f->sent_at[0]));
		f->sent--;
	}
	f->sent_at[f->sent++] = f->now;
}

/* f->text, from outside. */
static void push_foreign(struct gn_forth *f, size_t len)
{
	size_t size;

	for (size_t i = 0; i < len; i += size) {
		if (decode(f->text + i, len - i, &size) == '?') {
			f->text[i] = '?';
		}
	}
	push_text(f, f->text, len);
}

/* ( -- text address ) */
static void get_message(struct gn_forth *f)
{
	struct gn_addr from;
	uint8_t address[4 * GN_ADDR_SIZE];
	size_t len = 0, n = 0;

	if (!f->host.receive(f->host.ctx, &from, NULL, &len)) {
		f->blocked = GET_MESSAGE;
		return;
	}
	/* First see to it that it can be kept, for then it is gone at the host. The
	 * longest message and its address, wherever they find room. */
	if (f->depth > GN_FORTH_STACK - 2) {
		fail(f, GN_FORTH_OVERFLOW);
		return;
	}
	make_room(f, lines_of(GN_FORTH_STRING_MAX) + 1);
	if (f->error || !f->host.receive(f->host.ctx, &from, f->text, &len)) {
		return;
	}
	push_foreign(f, len);
	for (size_t i = 0; i < GN_ADDR_SIZE; i++) { /* 01.03.07.12 */
		uint8_t b = from.b[i];

		if (b >= 100) {
			address[n++] = (uint8_t)('0' + b / 100);
		}
		address[n++] = (uint8_t)('0' + b / 10 % 10);
		address[n++] = (uint8_t)('0' + b % 10);
		address[n++] = '.';
	}
	push_text(f, address, n - 1);
}

/* ( text -- characters ), or ( text index -- character ) */
static void look_into(struct gn_forth *f, bool for_one)
{
	int32_t index = for_one ? pop_number(f) : -1, c = 0, count = 0;
	uint32_t string = pop_string(f);
	size_t len = f->error ? 0 : fetch(f, string), size;

	if (f->error) {
		return;
	}
	for (size_t i = 0; i < len; i += size) {
		c = decode(f->text + i, len - i, &size);
		if (count++ == index) {
			push(f, c, false);
			return;
		}
	}
	if (for_one) {
		fail(f, GN_FORTH_BAD_VALUE);
	}
	push(f, count, false);
}

/* ( text text -- text ) */
static void join(struct gn_forth *f)
{
	uint32_t second = pop_string(f), first = pop_string(f);
	size_t len = f->error ? 0 : fetch(f, first), more = f->error ? 0 : get(f, second, 1);

	if (len + more > GN_FORTH_STRING_MAX) {
		fail(f, GN_FORTH_TOO_LONG);
	}
	if (f->error) {
		return;
	}
	for (size_t i = 0; i < more; i++) {
		f->text[len + i] = *at(f, second + 1 + (uint32_t)i, false);
	}
	push_text(f, f->text, len + more);
}

/* ( text start count -- text ), in characters; as many as there are */
static void part(struct gn_forth *f)
{
	int32_t count = pop_number(f), start = pop_number(f);
	uint32_t string = pop_string(f);
	size_t len, size, from = 0, to;

	if (count < 0 || start < 0) {
		fail(f, GN_FORTH_BAD_VALUE);
	}
	if (f->error) {
		return;
	}
	len = fetch(f, string);
	for (; from < len && start; from += size, start--) {
		decode(f->text + from, len - from, &size);
	}
	for (to = from; to < len && count; to += size, count--) {
		decode(f->text + to, len - to, &size);
	}
	push_text(f, f->text + from, to - from);
}

/* ( text wanted -- index ), -1 if it is not in there */
static void position(struct gn_forth *f)
{
	uint32_t wanted = pop_string(f), string = pop_string(f);
	size_t len = f->error ? 0 : fetch(f, string), n = f->error ? 0 : get(f, wanted, 1), size;
	int32_t index = 0;

	for (size_t i = 0; i + n <= len; i += size, index++) {
		size_t k = 0;

		while (k < n && f->text[i + k] == *at(f, wanted + 1 + (uint32_t)k, false)) {
			k++;
		}
		if (k == n) {
			push(f, index, false);
			return;
		}
		decode(f->text + i, len - i, &size);
	}
	push(f, -1, false);
}

static bool to_number(const uint8_t *text, size_t len, int32_t *v, bool *large)
{
	bool minus = len && *text == '-';
	uint32_t u = 0;
	size_t i = len && (minus || *text == '+');

	*v = 0;
	*large = false;
	if (i == len) {
		return false;
	}
	for (; i < len; i++) {
		if (text[i] < '0' || text[i] > '9') {
			return false;
		}
		*large = *large || u > (0x80000000u - (uint32_t)(text[i] - '0')) / 10;
		u = u * 10 + (uint32_t)(text[i] - '0');
	}
	*large = *large || (u == 0x80000000u && !minus);
	*v = (int32_t)(minus ? 0u - u : u);
	return true;
}

/* The name of a file, from the stack. */
static struct gn_app_name pop_file(struct gn_forth *f)
{
	struct gn_app_name name = {{0}};
	uint32_t string = pop_string(f);

	if (!f->error && !gn_app_name_from(&name, f->text, fetch(f, string))) {
		fail(f, GN_FORTH_BAD_VALUE);
	}
	return name;
}

/* False if this has to wait, for the sake of the flash chip. */
static bool may_store(struct gn_forth *f, unsigned op, uint8_t before)
{
	const int64_t most = (int64_t)GN_FORTH_WRITES * GN_FORTH_WRITE_EVERY;
	int64_t paid = (f->written > f->now ? f->written : f->now) + GN_FORTH_WRITE_EVERY;

	if (paid > f->now + most) {
		f->wait_until = paid - most;
		f->depth = before;
		f->blocked = (uint8_t)op;
		return false;
	}
	f->written = paid;
	return true;
}

static void use_file(struct gn_forth *f, unsigned op)
{
	uint8_t before = f->depth;
	struct gn_app_name name = pop_file(f);
	int32_t line = op == GET_LINE || op == PUT_LINE ? pop_number(f) : 0, lines;
	uint32_t string = op == PUT_LINE ? pop_string(f) : 0;
	size_t len = 0;

	if (f->error) {
		return;
	}
	if (op == ERASE) {
		if (may_store(f, op, before) && !f->host.erase(f->host.files, &name)) {
			fail(f, GN_FORTH_STORAGE);
		}
		return;
	}
	lines = f->host.lines(f->host.files, &name);
	if (lines < 0) {
		fail(f, GN_FORTH_STORAGE);
	} else if (op == LINES) {
		push(f, lines, false);
	} else if (line < 0 || line >= lines + (op == PUT_LINE)) {
		fail(f, GN_FORTH_BAD_VALUE);
	} else if (op == GET_LINE) {
		if (!f->host.get_line(f->host.files, &name, (uint32_t)line, f->text, &len)) {
			fail(f, GN_FORTH_STORAGE);
			return;
		}
		push_foreign(f, len);
	} else if (may_store(f, op, before)) {
		len = fetch(f, string);
		if (!f->error && !f->host.put_line(f->host.files, &name, (uint32_t)line, f->text, len)) {
			fail(f, GN_FORTH_STORAGE);
		}
	}
}

/* The word `op` anew: its address in the dictionary, or 0 if it is as built in. */
static uint32_t replacement(struct gn_forth *f, unsigned op)
{
	return f->replaced && f->replaced >> op & 1 ? find(f, names[op]) : 0;
}

static void execute(struct gn_forth *f, unsigned op)
{
	bool sa, sb, sc;
	int32_t a, b, c;
	uint32_t addr;
	uint8_t utf8[4];

	switch (op) {
	case EQUAL:
	case UNEQUAL:
		compare(f, op == EQUAL);
		break;
	case INVERT:
		push(f, ~pop_number(f), false);
		break;
	case NEGATE:
		push(f, (int32_t)(0u - (uint32_t)pop_number(f)), false);
		break;
	case DUP:
		a = pop(f, &sa);
		push(f, a, sa);
		push(f, a, sa);
		break;
	case DROP:
		pop(f, &sa);
		break;
	case SWAP:
		b = pop(f, &sb);
		a = pop(f, &sa);
		push(f, b, sb);
		push(f, a, sa);
		break;
	case OVER:
		b = pop(f, &sb);
		a = pop(f, &sa);
		push(f, a, sa);
		push(f, b, sb);
		push(f, a, sa);
		break;
	case ROT:
		c = pop(f, &sc);
		b = pop(f, &sb);
		a = pop(f, &sa);
		push(f, b, sb);
		push(f, c, sc);
		push(f, a, sa);
		break;
	case FETCH:
		addr = cell(f);
		if (!f->error) {
			a = (int32_t)get(f, addr, 4);
			push(f, a, get(f, addr + 4, 1));
		}
		break;
	case STORE:
		addr = cell(f);
		a = pop(f, &sa);
		if (!f->error) {
			put(f, addr, (uint32_t)a, 4);
			put(f, addr + 4, sa, 1);
		}
		break;
	case ALLOT:
		allot(f, pop_number(f));
		break;
	case INDEX:
		if (!f->loops) {
			fail(f, GN_FORTH_NO_LOOP);
			break;
		}
		push(f, f->loop[f->loops - 1].index, false);
		break;
	case PRINT:
		print(f);
		break;
	case EMIT:
		a = pop_number(f);
		b = (int32_t)encode(a, utf8);
		if (!b) {
			fail(f, GN_FORTH_BAD_VALUE);
		}
		if (!f->error) {
			f->host.print(f->host.ctx, utf8, (size_t)b);
		}
		break;
	case CR:
		f->host.print(f->host.ctx, (const uint8_t *)"\n", 1);
		break;
	case WRITE:
		write(f);
		break;
	case PAGE:
		f->host.clear(f->host.ctx);
		break;
	case KEY:
		if (f->host.key(f->host.ctx, false) < 0) {
			f->blocked = KEY;
			break;
		}
		push(f, f->host.key(f->host.ctx, true), false);
		break;
	case HAS_KEY:
		push(f, -(f->host.key(f->host.ctx, false) >= 0), false);
		break;
	case BROADCAST:
		push(f, 0, true);
		break;
	case WAIT:
		a = pop_number(f);
		if (a < 0) {
			fail(f, GN_FORTH_BAD_VALUE);
		}
		if (!f->error) {
			f->wait_until = f->now + a;
		}
		break;
	case SEND:
		send(f);
		break;
	case GET_MESSAGE:
		get_message(f);
		break;
	case HAS_MESSAGE: {
		struct gn_addr from;
		size_t len;

		push(f, -f->host.receive(f->host.ctx, &from, NULL, &len), false);
		break;
	}
	case LENGTH:
	case CHAR_AT:
		look_into(f, op == CHAR_AT);
		break;
	case JOIN:
		join(f);
		break;
	case PART:
		part(f);
		break;
	case POSITION:
		position(f);
		break;
	case TO_TEXT: {
		uint8_t digits[DIGITS];
		size_t i = format(pop_number(f), digits);

		push_text(f, digits + i, DIGITS - i);
		break;
	}
	case TO_CHARACTER:
		b = (int32_t)encode(pop_number(f), utf8);
		if (!b) {
			fail(f, GN_FORTH_BAD_VALUE);
		}
		push_text(f, utf8, (size_t)b);
		break;
	case TO_NUMBER: {
		uint32_t string = pop_string(f);
		size_t len = f->error ? 0 : fetch(f, string);

		sa = to_number(f->text, len, &a, &sb) && !sb;
		push(f, sa ? a : 0, false);
		push(f, -sa, false);
		break;
	}
	case LINES:
	case GET_LINE:
	case PUT_LINE:
	case ERASE:
		use_file(f, op);
		break;
	default:
		if (op >= PLUS && op < WORDS) {
			calculate(f, op);
		} else {
			fail(f, GN_FORTH_MEMORY);
		}
	}
}

/* Do what the name at `e` stands for, and then go on at `back`. */
static void call(struct gn_forth *f, uint32_t e, uint32_t back)
{
	uint32_t value = get(f, e + NAME_VALUE, 4);

	switch (get(f, e + NAME_KIND, 1)) {
	case VALUE:
		push(f, (int32_t)value, get(f, e + NAME_IS_STRING, 1));
		f->pc = back;
		break;
	case WORD:
		if (f->calls == GN_FORTH_CALLS) {
			fail(f, GN_FORTH_TOO_DEEP);
			break;
		}
		f->call[f->calls++] = back;
		f->pc = value;
		break;
	default: {
		size_t len = fetch(f, e + NAME_LENGTH);

		if (len > GN_FORTH_NAME_MAX) {
			fail(f, GN_FORTH_MEMORY);
			break;
		}
		memcpy(f->token, f->text, len);
		f->token[len] = 0;
		fail(f, GN_FORTH_UNKNOWN_WORD);
	}
	}
}

static void step(struct gn_forth *f)
{
	unsigned op = *at(f, f->pc, false);
	uint32_t pc = f->pc + 1, e;
	bool is_string;
	int32_t v;

	switch (op) {
	case RETURN:
		if (!f->calls) {
			fail(f, GN_FORTH_MEMORY);
			break;
		}
		f->pc = f->call[--f->calls];
		return;
	case BYTE:
		v = (int32_t)get(f, pc, 1);
		push(f, v < 128 ? v : v - 256, false);
		pc += 1;
		break;
	case NUMBER:
		push(f, (int32_t)get(f, pc, 4), false);
		pc += 4;
		break;
	case STRING:
		push(f, (int32_t)pc, true);
		pc += 1 + get(f, pc, 1);
		break;
	case SAY: {
		size_t len = fetch(f, pc);

		if (!f->error) {
			f->host.print(f->host.ctx, f->text, len);
		}
		pc += 1 + (uint32_t)len;
		break;
	}
	case CALL:
		call(f, get(f, pc, 2) * 4, pc + 2);
		return;
	case JUMP:
		pc = get(f, pc, 3);
		break;
	case JUMP_IF_NOT:
		v = pop(f, &is_string);
		pc = v || is_string ? pc + 3 : get(f, pc, 3);
		break;
	case ENTER: {
		int32_t start = pop_number(f), limit = pop_number(f);

		if (start >= limit) {
			pc = get(f, pc, 3);
			break;
		}
		if (f->loops == GN_FORTH_LOOPS) {
			fail(f, GN_FORTH_TOO_DEEP);
			break;
		}
		f->loop[f->loops].index = start;
		f->loop[f->loops++].limit = limit;
		pc += 3;
		break;
	}
	case NEXT:
		if (!f->loops) {
			fail(f, GN_FORTH_MEMORY);
			break;
		}
		if (++f->loop[f->loops - 1].index < f->loop[f->loops - 1].limit) {
			pc = get(f, pc, 3);
		} else {
			f->loops--;
			pc += 3;
		}
		break;
	default:
		e = replacement(f, op & 63);
		if (e && op < WORDS) {
			call(f, e, pc);
			return;
		}
		execute(f, op);
	}
	f->pc = pc;
	if (!pc) { /* that would mean: read on in the source text */
		fail(f, GN_FORTH_MEMORY);
	}
}

/* --- Reading the source text --------------------------------------------- */

enum token { END, NAME, LITERAL, OUTPUT }; /* the last two are in f->text */

static int next(struct gn_forth *f)
{
	int c = f->pushed_back;

	if (c != NOTHING) {
		f->pushed_back = NOTHING;
	} else {
		c = f->host.source(f->host.ctx);
	}
	if (c == '\n') {
		f->reading++;
	}
	return c;
}

static void push_back(struct gn_forth *f, int c)
{
	if (c == '\n') {
		f->reading--;
	}
	f->pushed_back = c < 0 ? NOTHING : c;
}

static bool is_space(int c)
{
	return c == ' ' || (c >= '\t' && c <= '\r');
}

static void skip_to(struct gn_forth *f, int end)
{
	int c;

	do {
		c = next(f);
	} while (c >= 0 && c != end);
	if (c < 0 && end != '\n') {
		fail(f, GN_FORTH_SYNTAX);
	}
}

/* Up to the next quotation mark. */
static size_t read_string(struct gn_forth *f)
{
	size_t len = 0;
	int c = next(f);

	if (c == ' ') { /* only separates the string from the word */
		c = next(f);
	}
	for (; c >= 0 && c != '"'; c = next(f)) {
		if (len == GN_FORTH_STRING_MAX) {
			fail(f, GN_FORTH_TOO_LONG);
			return 0;
		}
		f->text[len++] = (uint8_t)c;
	}
	if (c < 0) {
		fail(f, GN_FORTH_SYNTAX);
	}
	return len;
}

static enum token read_token(struct gn_forth *f, size_t *len)
{
	int c, first;

	*len = 0;
	for (;;) {
		c = next(f);
		if (is_space(c)) {
			continue;
		}
		if (c == '(') {
			skip_to(f, ')');
			if (f->error) {
				return END;
			}
			continue;
		}
		if (c == '\\') {
			int after = next(f);

			push_back(f, after);
			if (after < 0 || is_space(after)) {
				skip_to(f, '\n');
				continue;
			}
		}
		break;
	}
	for (first = c; c >= 0 && !is_space(c); c = next(f)) {
		if (*len == 1 && c == '"' && (first == '.' || first == 's' || first == 'S')) {
			*len = read_string(f);
			return first == '.' ? OUTPUT : LITERAL;
		}
		if (*len == GN_FORTH_NAME_MAX) {
			fail(f, GN_FORTH_TOO_LONG);
			break;
		}
		f->token[(*len)++] = (char)(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
	}
	f->token[*len] = 0;
	push_back(f, c);
	return *len ? NAME : END;
}

/* Is f->token a number? */
static bool parse_number(struct gn_forth *f, int32_t *v)
{
	bool large, is_number = to_number((const uint8_t *)f->token, strlen(f->token), v, &large);

	if (large) {
		fail(f, GN_FORTH_TOO_LONG);
	}
	return is_number;
}

/* --- Compiler ------------------------------------------------------------ */

static uint32_t add_jump(struct gn_forth *f, unsigned op, uint32_t to)
{
	add(f, op, 1);
	add(f, to, 3);
	return f->here - 3;
}

static void begin(struct gn_forth *f, unsigned kind, uint32_t start, uint32_t patch)
{
	if (f->nesting == GN_FORTH_NESTING) {
		fail(f, GN_FORTH_TOO_DEEP);
		return;
	}
	f->open[f->nesting].kind = (uint8_t)kind;
	f->open[f->nesting].start = start;
	f->open[f->nesting++].patch = patch;
}

static void compile_control(struct gn_forth *f, unsigned op)
{
	unsigned i = f->nesting ? f->nesting - 1u : 0;
	unsigned kind = f->nesting ? f->open[i].kind : NONE;
	uint32_t patch;

	switch (op) {
	case IF:
		begin(f, IF, 0, add_jump(f, JUMP_IF_NOT, 0));
		return;
	case BEGIN:
		begin(f, BEGIN, f->here, 0);
		return;
	case DO:
		patch = add_jump(f, ENTER, 0);
		begin(f, DO, f->here, patch);
		return;
	default:
		break;
	}
	if (op == ELSE && kind == IF) {
		patch = add_jump(f, JUMP, 0);
		put(f, f->open[i].patch, f->here, 3);
		f->open[i].kind = ELSE;
		f->open[i].patch = patch;
		return;
	}
	if (op == WHILE && kind == BEGIN) {
		f->open[i].kind = WHILE;
		f->open[i].patch = add_jump(f, JUMP_IF_NOT, 0);
		return;
	}
	if (op == THEN && (kind == IF || kind == ELSE)) {
		put(f, f->open[i].patch, f->here, 3);
	} else if (op == UNTIL && kind == BEGIN) {
		add_jump(f, JUMP_IF_NOT, f->open[i].start);
	} else if (op == AGAIN && kind == BEGIN) {
		add_jump(f, JUMP, f->open[i].start);
	} else if (op == REPEAT && kind == WHILE) {
		add_jump(f, JUMP, f->open[i].start);
		put(f, f->open[i].patch, f->here, 3);
	} else if (op == LOOP && kind == DO) {
		add_jump(f, NEXT, f->open[i].start);
		put(f, f->open[i].patch, f->here, 3);
	} else if (op == SEMICOLON && !f->nesting) {
		uint32_t code = f->defining_from;

		add(f, RETURN, 1);
		if (code == f->defining) { /* the name is new, and the code behind it */
			code += NAME_TEXT + get(f, f->defining + NAME_LENGTH, 1);
		}
		define(f, f->defining, WORD, (int32_t)code, false);
		if (!f->error) {
			f->defining = 0;
		}
		return;
	} else {
		fail(f, GN_FORTH_SYNTAX);
		return;
	}
	f->nesting--;
}

static void compile(struct gn_forth *f, enum token kind, size_t len)
{
	unsigned op;
	uint32_t e;
	int32_t v;

	if (kind != NAME) {
		add(f, kind == LITERAL ? STRING : SAY, 1);
		add_text(f, f->text, len);
		return;
	}
	op = built_in(f->token);
	if (op && op <= SEMICOLON) {
		compile_control(f, op);
		return;
	}
	if (parse_number(f, &v)) {
		if (v >= -128 && v < 128) {
			add(f, BYTE, 1);
			add(f, (uint32_t)v & 0xFF, 1);
		} else {
			add(f, NUMBER, 1);
			add(f, (uint32_t)v, 4);
		}
		return;
	}
	if (op) { /* if it is defined anew, now or later, step() notices */
		add(f, op, 1);
		return;
	}
	e = find(f, f->token);
	if (!e) {
		/* Not known yet. Its name goes here, and the code jumps over it. */
		uint32_t patch = add_jump(f, JUMP, 0);

		e = find_or_add(f, f->token);
		if (!f->error) {
			put(f, patch, f->here, 3);
		}
	}
	add(f, CALL, 1);
	add(f, e / 4, 2);
}

/* Read a token and do what it says. False at the end of the text. */
static bool interpret(struct gn_forth *f)
{
	size_t len;
	enum token kind = read_token(f, &len);
	unsigned op;
	uint32_t e;
	int32_t v;
	bool is_string;

	if (f->error) {
		return true;
	}
	if (kind == END) {
		if (f->defining) {
			fail(f, GN_FORTH_SYNTAX);
		}
		return f->defining;
	}
	if (f->defining) {
		compile(f, kind, len);
		return true;
	}
	if (kind == OUTPUT) {
		f->host.print(f->host.ctx, f->text, len);
		return true;
	}
	if (kind == LITERAL) {
		uint32_t string = f->here;

		add_text(f, f->text, len);
		push(f, (int32_t)string, true);
		return true;
	}
	op = built_in(f->token);
	switch (op) {
	case COLON:
	case VARIABLE:
	case CONSTANT:
		if (read_token(f, &len) != NAME) {
			fail(f, GN_FORTH_SYNTAX);
		}
		if (f->error) {
			return true;
		}
		if (op == COLON) {
			f->defining_from = f->here;
			f->nesting = 0;
			e = find(f, f->token);
			if (!e) {
				while (f->here % 4 && !f->error) {
					add(f, 0, 1);
				}
				f->defining_from = f->here;
				e = find_or_add(f, f->token);
			}
			f->defining = e;
			return true;
		}
		if (op == CONSTANT) {
			v = pop(f, &is_string);
			if (is_string && (uint32_t)v >= f->texts) { /* this one is to stay */
				size_t n = fetch(f, (uint32_t)v);

				v = (int32_t)f->here;
				add_text(f, f->text, n);
			}
		} else {
			v = (int32_t)f->cells;
			is_string = false;
			allot(f, 1);
		}
		if (!f->error) {
			e = find_or_add(f, f->token);
			define(f, e, VALUE, v, is_string);
		}
		return true;
	default:
		break;
	}
	if (op && op < SEMICOLON) {
		fail(f, GN_FORTH_SYNTAX);
		return true;
	}
	if (parse_number(f, &v)) {
		push(f, v, false);
		return true;
	}
	e = op && !(f->replaced >> op & 1) ? 0 : find(f, f->token);
	if (e) {
		call(f, e, 0);
	} else if (op > SEMICOLON) {
		execute(f, op);
	} else {
		fail(f, GN_FORTH_UNKNOWN_WORD);
	}
	return true;
}

/* --- Interface ----------------------------------------------------------- */

void gn_forth_init(struct gn_forth *f, const struct gn_forth_host *host, uint32_t size)
{
	memset(f, 0, sizeof(*f));
	f->host = *host;
	f->size = size;
	f->texts = size - size / GN_FORTH_TEXTS / GN_FORTH_LINE * GN_FORTH_LINE;
	f->reading = 1;
	f->pushed_back = NOTHING;
	f->wait_until = INT64_MIN;
	add_text(f, (const uint8_t *)everybody, sizeof(everybody) - 1);
}

void gn_forth_stop(struct gn_forth *f)
{
	enum gn_forth_error error = f->error;

	if (f->defining) { /* as if it had not begun */
		forget(f, f->defining_from);
		f->defining = 0;
	}
	f->error = error;
	f->depth = f->calls = f->loops = f->blocked = 0;
	f->pc = 0;
	f->wait_until = INT64_MIN;
	if (f->pushed_back != NOTHING) {
		next(f);
	}
}

enum gn_forth_status gn_forth_run(struct gn_forth *f, int64_t now, unsigned steps)
{
	f->now = now;
	f->error = GN_FORTH_OK;
	if (now < f->wait_until) {
		return GN_FORTH_WAITING;
	}
	while (steps--) {
		if (f->blocked) {
			unsigned op = f->blocked;

			f->blocked = 0;
			execute(f, op);
		} else if (f->pc) {
			step(f);
		} else if (!interpret(f)) {
			return GN_FORTH_DONE;
		}
		if (f->error) {
			f->line = f->reading;
			gn_forth_stop(f);
			return GN_FORTH_FAILED;
		}
		if (now < f->wait_until) {
			return GN_FORTH_WAITING;
		}
		if (f->blocked) {
			return f->blocked == KEY ? GN_FORTH_KEY : f->blocked == SEND ? GN_FORTH_SENDING : GN_FORTH_MESSAGE;
		}
	}
	return GN_FORTH_BUSY;
}

const char *gn_forth_error_text(enum gn_forth_error error)
{
	static const char *const text[] = {
		"ok", "unknown word", "stack is empty", "stack is full", "nested too deeply",
		"number or text expected", "value not allowed", "no such variable", "division by zero",
		"incomplete or misplaced", "too long", "memory is full", "I outside of a loop", "memory fault",
		"files are full or damaged",
		"message too long", "may not broadcast",
	};

	return (size_t)error < sizeof(text) / sizeof(text[0]) ? text[error] : "?";
}
