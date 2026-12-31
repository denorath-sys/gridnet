/* SPDX-License-Identifier: GPL-3.0-only */
/* As much of a C library as the stress programs need, on bare QEMU. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern char heap_start[];

void finish(int status);
void finish(int status)
{
	/* The machine's test device: ends QEMU with this exit status. */
	*(volatile unsigned *)0x100000 = status ? (unsigned)status << 16 | 0x3333 : 0x5555;
	for (;;) {
	}
}

void abort(void)
{
	finish(1);
}

static void put(char c)
{
	*(volatile char *)0x10000000 = c; /* UART */
}

int printf(const char *format, ...)
{
	va_list args;

	va_start(args, format);
	for (; *format; format++) {
		if (*format != '%') {
			put(*format);
			continue;
		}
		if (*++format == '0') {
			format += 2; /* %08x */
		}
		if (*format == 's') {
			for (const char *s = va_arg(args, const char *); *s; s++) {
				put(*s);
			}
		} else if (*format == 'x') {
			const unsigned n = va_arg(args, unsigned);

			for (int shift = 28; shift >= 0; shift -= 4) {
				put("0123456789abcdef"[n >> shift & 15]);
			}
		} else { /* %u */
			unsigned n = va_arg(args, unsigned);
			char digits[10];
			int count = 0;

			do {
				digits[count++] = (char)('0' + n % 10);
			} while (n /= 10);
			while (count) {
				put(digits[--count]);
			}
		}
	}
	va_end(args);
	return 0;
}

int puts(const char *s)
{
	return printf("%s\n", s);
}

void assert_failed(const char *what, const char *file, unsigned line)
{
	printf("%s:%u: failed: %s\n", file, line, what);
	finish(1);
}

/* Never gives anything back: QEMU has memory enough for one run. */
void *malloc(size_t size)
{
	static char *next;
	char *p = next ? next : heap_start;

	next = p + ((size + 15) & ~(size_t)15);
	return p;
}

void *calloc(size_t count, size_t size)
{
	return memset(malloc(count * size), 0, count * size);
}

void free(void *p)
{
	(void)p;
}

void *memcpy(void *restrict to, const void *restrict from, size_t len)
{
	return memmove(to, from, len);
}

void *memmove(void *to, const void *from, size_t len)
{
	unsigned char *t = to;
	const unsigned char *f = from;

	if (t < f) {
		while (len--) {
			*t++ = *f++;
		}
	} else {
		while (len--) {
			t[len] = f[len];
		}
	}
	return to;
}

void *memset(void *to, int c, size_t len)
{
	for (unsigned char *t = to; len--;) {
		*t++ = (unsigned char)c;
	}
	return to;
}

int memcmp(const void *a, const void *b, size_t len)
{
	for (const unsigned char *p = a, *q = b; len--; p++, q++) {
		if (*p != *q) {
			return *p - *q;
		}
	}
	return 0;
}

/* 64-bit division, which comes with a chip's compiler but not with clang alone. */
unsigned long long __udivdi3(unsigned long long n, unsigned long long d);
long long __divdi3(long long n, long long d);

unsigned long long __udivdi3(unsigned long long n, unsigned long long d)
{
	unsigned long long q = 0, rest = 0;

	for (int i = 63; i >= 0; i--) {
		rest = rest << 1 | (n >> i & 1);
		if (rest >= d) {
			rest -= d;
			q |= 1ull << i;
		}
	}
	return q;
}

long long __divdi3(long long n, long long d)
{
	const unsigned long long q = __udivdi3(n < 0 ? 0 - (unsigned long long)n : (unsigned long long)n,
					       d < 0 ? 0 - (unsigned long long)d : (unsigned long long)d);

	return (n < 0) != (d < 0) ? -(long long)q : (long long)q;
}

char *strcpy(char *restrict to, const char *restrict from)
{
	return memcpy(to, from, strlen(from) + 1);
}

size_t strlen(const char *s)
{
	size_t n = 0;

	while (s[n]) {
		n++;
	}
	return n;
}

int strcmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++, b++;
	}
	return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t most)
{
	for (; most; most--, a++, b++) {
		if (*a != *b || !*a) {
			return (unsigned char)*a - (unsigned char)*b;
		}
	}
	return 0;
}

char *strchr(const char *s, int c)
{
	for (; *s != (char)c; s++) {
		if (!*s) {
			return NULL;
		}
	}
	return (char *)s;
}

size_t strcspn(const char *s, const char *any)
{
	size_t n = 0;

	for (; s[n]; n++) {
		for (const char *a = any; *a; a++) {
			if (s[n] == *a) {
				return n;
			}
		}
	}
	return n;
}
