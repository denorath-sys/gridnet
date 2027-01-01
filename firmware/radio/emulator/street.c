/* SPDX-License-Identifier: GPL-3.0-only */
/* Two homes with a Terminal and an Adapter each, on one powerline: four times the real program for the ESP32-C3, in
 * Espressif's QEMU, and this on the PC between them. It plays the air, which QEMU does not have,
 * the modems of the Adapters (../../tests/modem.h) with the powerline,
 * the main processors, with the code they have (../../src/console/screen.c), and the people: they
 * read the light of the Adapter and pull the plug.
 *
 *     street <qemu-system-riscv32> <directory with terminal_emulated.bin and adapter_emulated.bin>
 */
#define _GNU_SOURCE
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* This PC does not always get to it in time. */
#define MODEM_TIC 200
#include "../../tests/modem.h"
#include "pairing.h"
#include "screen.h"

#define HOMES 2
#define UNITS (2 * HOMES) /* first the Terminals, then the Adapters */

enum { END = 0xC0, ESCAPE = 0xDB, ESCAPED_END = 0xDC, ESCAPED_ESCAPE = 0xDD };

static struct unit {
	int me;
	pid_t qemu;
	int console, air, listener[2];
	unsigned starts; /* of the program */
	uint8_t frame[300];
	size_t len;
	bool escaped;
	bool light;
	bool sleeps; /* a Terminal, whose radio does not listen to the mesh */
	int joined;
	char name[33], passphrase[65]; /* of its network */
	struct gn_screen screen;
	struct gn_reply last;
	uint8_t bytes[256];
	unsigned replies;
	uint32_t highest;
	struct modem modem; /* of an Adapter, whose console it is on */
	uint8_t said[251]; /* on the powerline, until: */
	size_t said_len;
	int64_t begins, ends;
	bool collided;
} unit[UNITS];

static const char *qemu, *dir;
static unsigned missed, on_mesh, on_links, on_line, collisions;
static bool apart; /* no radio reaches from one home to the other */
static uint16_t least_stack[2] = {UINT16_MAX, UINT16_MAX};

static int64_t now(void)
{
	static int64_t zero;
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	if (!zero) {
		zero = (int64_t)t.tv_sec * 1000 - 1;
	}
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000 - zero;
}

static void say(const char *format, ...)
{
	va_list args;

	printf("%6.1f s  ", (double)now() / 1000);
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
	fflush(stdout);
}

static void stop_all(void)
{
	for (int i = 0; i < UNITS; i++) {
		if (unit[i].qemu > 0) {
			kill(unit[i].qemu, SIGKILL);
		}
	}
}

static void give_up(int sig)
{
	stop_all();
	signal(sig, SIG_DFL);
	raise(sig);
}

/* ----------------------------------- air ---------------------------------- */

static void send_all(int fd, const uint8_t *data, size_t len)
{
	while (fd >= 0 && len) {
		const ssize_t n = write(fd, data, len);

		if (n < 0 && errno == EAGAIN) {
			struct pollfd p = {fd, POLLOUT, 0};

			poll(&p, 1, 100);
		} else if (n <= 0) {
			return;
		} else {
			data += n;
			len -= (size_t)n;
		}
	}
}

static void tell(int whom, char what, const void *a, size_t a_len, const void *b, size_t b_len)
{
	uint8_t out[700];
	size_t n = 0;

	out[n++] = (uint8_t)what;
	for (size_t i = 0; i < a_len + b_len; i++) {
		const uint8_t c = i < a_len ? ((const uint8_t *)a)[i] : ((const uint8_t *)b)[i - a_len];

		if (c == END || c == ESCAPE) {
			out[n++] = ESCAPE;
			out[n++] = c == END ? ESCAPED_END : ESCAPED_ESCAPE;
		} else {
			out[n++] = c;
		}
	}
	out[n++] = END;
	send_all(unit[whom].air, out, n);
}

static void network_ends(int whose)
{
	for (int i = 0; i < HOMES; i++) {
		if (unit[i].joined == whose) {
			unit[i].joined = -1;
			tell(i, 'x', NULL, 0, NULL, 0);
		}
	}
}

static void mains(struct unit *u, bool on)
{
	const uint8_t v = on;

	tell(u->me, 'v', &v, 1, NULL, 0);
}

static void from_air(struct unit *u, const uint8_t *f, size_t len)
{
	const size_t name = 1 + strnlen((const char *)f + 1, len - 1) + 1; /* what is behind it */
	uint16_t left;
	uint32_t seed;
	uint8_t mac[6] = {2, 0, 0, 0, 0, (uint8_t)u->me};

	switch (f[0]) {
	case 't':
	case 'a':
		assert((f[0] == 't') == (u->me < HOMES));
		u->starts++;
		u->joined = -1;
		u->sleeps = false;
		network_ends(u->me);
		u->name[0] = 0;
		do {
			assert(getentropy(&seed, sizeof(seed)) == 0);
		} while (!seed);
		tell(u->me, 'r', &seed, sizeof(seed), NULL, 0);
		if (f[0] == 'a') {
			mains(u, true);
		}
		break;
	case 'M':
		on_mesh++;
		assert(len > 1 && len <= 251);
		for (int i = 0; i < UNITS; i++) {
			const int8_t strength = i % HOMES == u->me % HOMES ? -40 : -65;

			if (i != u->me && unit[i].sleeps) {
				missed++;
			} else if (i != u->me && (!apart || i % HOMES == u->me % HOMES)) {
				tell(i, 'm', &strength, 1, f + 1, len - 1);
			}
		}
		tell(u->me, 's', NULL, 0, NULL, 0);
		break;
	case 'L':
		on_links++;
		assert(len > 7);
		if (u->me < HOMES ? u->joined >= 0 : unit[f[6]].joined == u->me) {
			tell(u->me < HOMES ? u->joined : f[6], 'l', mac, 6, f + 7, len - 7);
		}
		break;
	case 'S':
		for (int i = HOMES; i < UNITS; i++) {
			const int8_t strength = i % HOMES == u->me ? -40 : -65;

			if (unit[i].name[0] && (!apart || i % HOMES == u->me)) {
				tell(u->me, 'f', &strength, 1, unit[i].name, strlen(unit[i].name) + 1);
			}
		}
		tell(u->me, 'e', NULL, 0, NULL, 0);
		break;
	case 'J':
		u->joined = -1;
		for (int i = HOMES; i < UNITS; i++) {
			if (unit[i].name[0] && !strcmp(unit[i].name, (const char *)f + 1) &&
			    strlen(unit[i].passphrase) == len - name &&
			    !memcmp(unit[i].passphrase, f + name, len - name)) {
				u->joined = i;
			}
		}
		tell(u->me, u->joined < 0 ? 'x' : 'j', NULL, 0, NULL, 0);
		break;
	case 'Q':
		u->joined = -1;
		break;
	case 'A':
		network_ends(u->me);
		assert(name < len && name <= sizeof(u->name) && len - name == 32);
		strcpy(u->name, (const char *)f + 1);
		memcpy(u->passphrase, f + name, 32);
		u->passphrase[32] = 0;
		break;
	case 'P':
		assert(len == 2 && u->me < HOMES);
		u->sleeps = !f[1];
		break;
	case 'H':
		memcpy(&left, f + 1, 2);
		least_stack[u->me < HOMES] = left < least_stack[u->me < HOMES] ? left : least_stack[u->me < HOMES];
		break;
	case 'R':
		modem_reset(&u->modem, f[1], now());
		break;
	case 'T': /* When it goes up again we may learn too late from here: see pass(). */
		if (f[1]) {
			modem_request(&u->modem, false, now());
			modem_request(&u->modem, true, now());
		}
		break;
	case 'I':
		u->light = f[1];
		break;
	default:
		say("unit %d: frame %02x of %zu bytes?", u->me, f[0], len);
		break;
	}
}

/* -------------------------------- powerline ------------------------------- */

static void to_host(void *ctx, const uint8_t *data, size_t len) { send_all(((struct unit *)ctx)->console, data, len); }
static uint32_t any(void *ctx, uint32_t below) { return (void)ctx, (uint32_t)rand() % below; }

static void to_line(void *ctx, const uint8_t *data, size_t len, int64_t duration)
{
	struct unit *u = ctx;

	on_line++;
	memcpy(u->said, data, len);
	u->said_len = len;
	u->begins = now();
	u->ends = u->begins + duration;
	u->collided = false;
	for (int i = HOMES; i < UNITS; i++) {
		if (&unit[i] != u && unit[i].ends > u->begins) {
			unit[i].collided = u->collided = true;
			collisions++;
		}
	}
}

/* Returns when to come back. */
static int64_t run_line(int64_t next)
{
	for (int i = HOMES; i < UNITS; i++) {
		struct unit *u = &unit[i];

		for (int k = HOMES; k < UNITS; k++) {
			struct unit *to = &unit[k];

			if (k == i || !u->ends) {
				continue;
			}
			if (now() >= u->ends) {
				if (!u->collided && to->ends < u->begins) {
					modem_heard(&to->modem, u->said, u->said_len);
				}
			} else if (now() >= u->begins + 7) {
				modem_hears(&to->modem, u->ends);
			}
		}
		next = u->ends && u->ends < next ? u->ends : next;
		if (now() >= u->ends) {
			u->ends = 0;
		}
		modem_run(&u->modem, now());
		next = modem_next(&u->modem) < next ? modem_next(&u->modem) : next;
		next = now() + 5 < next && u->ends ? now() + 5 : next;
	}
	return next;
}

/* ----------------------------------- time --------------------------------- */

static void pass(int ms)
{
	const int64_t until = now() + ms;

	do {
		struct pollfd p[2 * UNITS];
		static uint8_t data[4096];
		int64_t next = until;

		for (int i = 0; i < UNITS; i++) {
			p[2 * i] = (struct pollfd){unit[i].console, POLLIN, 0};
			p[2 * i + 1] = (struct pollfd){unit[i].air, POLLIN, 0};
			if (i < HOMES) {
				next = gn_screen_next(&unit[i].screen) < next ? gn_screen_next(&unit[i].screen) : next;
			}
		}
		next = run_line(next);
		poll(p, 2 * UNITS, next > now() ? (int)(next - now()) : 0);
		for (int i = 0; i < UNITS; i++) {
			struct unit *u = &unit[i];
			ssize_t n = p[2 * i].revents & POLLIN ? read(u->console, data, sizeof(data)) : 0;

			for (ssize_t k = 0; k < n && i < HOMES; k++) {
				gn_screen_push(&u->screen, data[k], now());
			}
			if (n > 0 && i >= HOMES) {
				for (ssize_t k = 0; k < n; k++) { /* one by one: there may be something behind a frame */
					if (data[k] == 2 && !u->modem.in_len) {
						u->modem.asked = false;
					}
					modem_bytes(&u->modem, &data[k], 1, now());
				}
			}
			n = p[2 * i + 1].revents & POLLIN ? read(u->air, data, sizeof(data)) : 0;
			for (ssize_t k = 0; k < n; k++) {
				if (data[k] == END) {
					if (u->len) {
						from_air(u, u->frame, u->len);
					}
					u->len = 0;
				} else if (data[k] == ESCAPE) {
					u->escaped = true;
				} else if (u->len < sizeof(u->frame)) {
					u->frame[u->len++] = !u->escaped ? data[k] : data[k] == ESCAPED_END ? END : ESCAPE;
					u->escaped = false;
				}
			}
			if (i < HOMES) {
				gn_screen_run(&u->screen, now());
			}
		}
	} while (now() < until);
}

/* ---------------------------------- plugs --------------------------------- */

static int listen_at(const char *path)
{
	struct sockaddr_un a = {.sun_family = AF_UNIX};
	const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);

	snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
	unlink(path);
	assert(fd >= 0 && !bind(fd, (struct sockaddr *)&a, sizeof(a)) && !listen(fd, 1));
	return fd;
}

static void plug_in(struct unit *u)
{
	char flash[300], console[300], air[300];
	char *const args[] = {(char *)qemu, "-M", "esp32c3", "-nographic", "-monitor", "none", "-nic", "none",
			      "-drive", flash, "-serial", console, "-serial", air, NULL};

	snprintf(flash, sizeof(flash), "file=%s/flash%d.bin,if=mtd,format=raw", dir, u->me);
	snprintf(console, sizeof(console), "unix:%s/console%d", dir, u->me);
	snprintf(air, sizeof(air), "unix:%s/air%d", dir, u->me);
	u->len = 0;
	u->escaped = false;
	u->qemu = fork();
	assert(u->qemu >= 0);
	if (!u->qemu) {
		const int log = open("/dev/null", O_WRONLY);

		dup2(log, 1);
		execv(qemu, args);
		_exit(127);
	}
	u->console = accept4(u->listener[0], NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
	u->air = accept4(u->listener[1], NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
	assert(u->console >= 0 && u->air >= 0);
	if (u->me >= HOMES) {
		u->modem = (struct modem){.ctx = u, .to_host = to_host, .on_line = to_line, .random = any};
		modem_power(&u->modem, now());
	}
}

static void unplug(struct unit *u)
{
	kill(u->qemu, SIGKILL);
	waitpid(u->qemu, NULL, 0);
	u->qemu = 0;
	u->modem.dead = true;
	u->ends = 0;
	close(u->console);
	close(u->air);
	u->console = u->air = -1;
	u->joined = -1;
	u->light = false;
	u->name[0] = 0;
	network_ends(u->me);
}

/* --------------------------- the main processors -------------------------- */

static void on_write(void *ctx, const uint8_t *data, size_t len) { send_all(((struct unit *)ctx)->console, data, len); }
static void on_reply(void *ctx, const struct gn_reply *r)
{
	struct unit *u = ctx;

	u->last = *r;
	if (r->kind == GN_NEXT && r->status == GN_OK) {
		memcpy(u->bytes, r->is.mail.text, r->is.mail.len);
	} else if (r->kind == GN_PAIR_STATE && r->status == GN_OK) {
		for (unsigned i = 0; i < r->is.pairing.count; i++) {
			memcpy(u->bytes + 8 * i, r->is.pairing.found[i].id, 8);
		}
	}
	u->replies++;
}
static void on_news(void *ctx, uint8_t news) { (void)ctx, (void)news; }
static void on_other_key(void *ctx, uint32_t key, bool repeated)
{
	assert(false); /* there is no Bluetooth here */
}

static void on_live(void *ctx, struct gn_addr src, uint8_t type, enum gn_trust trust, const uint8_t *text, size_t len)
{
	(void)ctx, (void)src, (void)type, (void)trust, (void)text, (void)len;
}
static void on_silent(void *ctx, bool silent)
{
	if (silent) {
		say("terminal %d does not answer", ((struct unit *)ctx)->me);
	}
}
static void on_mismatch(void *ctx, uint8_t version)
{
	(void)ctx, (void)version;
	assert(false);
}

static const struct gn_reply *answer(struct unit *u, bool asked)
{
	const int64_t from = now();

	assert(asked);
	for (u->replies = 0; !u->replies; pass(5)) {
		assert(now() - from < 20000);
	}
	return &u->last;
}

static const struct gn_status *status(struct unit *u)
{
	assert(answer(u, gn_screen_ask(&u->screen, GN_STATUS, now()))->status == GN_OK);
	return &u->last.is.status;
}

static bool linked(struct unit *u) { return status(u)->iface[2].state == 2; }

static void until_links(bool up)
{
	const int64_t from = now();

	for (int i = 0; i < HOMES; i++) {
		while (linked(&unit[i]) != up) {
			pass(100);
			assert(now() - from < 60000);
		}
	}
	say("%s, after %.1f s", up ? "both Terminals use their Adapters" : "both Terminals use the mesh",
	    (double)(now() - from) / 1000);
}

static enum gn_pairing_step pairing(struct unit *u, enum gn_pairing_step step)
{
	for (int i = 0; i < 60 && answer(u, gn_screen_ask(&u->screen, GN_PAIR_STATE, now()))->is.pairing.step != step; i++) {
		pass(200);
	}
	return u->last.is.pairing.step;
}

/* Both at once, because it takes half a minute. */
static void read_lights(char code[HOMES][5])
{
	const int64_t end = now() + 90000;
	struct {
		int64_t dark;
		int digit, flashes;
		bool begun, was;
	} eye[HOMES] = {0};
	int done = 0;

	while (done < HOMES) {
		assert(now() < end);
		pass(5);
		done = 0;
		for (int i = 0; i < HOMES; i++) {
			const bool lit = unit[HOMES + i].light;

			eye[i].flashes += lit && !eye[i].was && eye[i].begun && eye[i].digit < 4;
			if (lit) {
				eye[i].dark = now();
			} else if (eye[i].dark && now() - eye[i].dark > 900 && eye[i].flashes) {
				code[i][eye[i].digit++] = (char)('0' + eye[i].flashes);
				eye[i].flashes = 0;
			} else if (eye[i].dark && now() - eye[i].dark > 3000) {
				eye[i].begun = true; /* it begins again */
			}
			eye[i].was = lit;
			done += eye[i].digit == 4;
		}
	}
}

static void pair_all(void)
{
	char code[HOMES][5] = {{0}};

	for (int i = 0; i < HOMES; i++) {
		struct unit *u = &unit[i];

		assert(answer(u, gn_screen_ask(&u->screen, GN_PAIR_SEEK, now()))->status == GN_OK);
		do {
			pass(500);
			assert(pairing(u, GN_PAIR_SEEKING) == GN_PAIR_SEEKING);
		} while (u->last.is.pairing.count < HOMES);
		/* The nearest is ours. */
		assert(answer(u, gn_screen_choose(&u->screen, u->bytes, false, now()))->status == GN_OK);
		assert(pairing(u, GN_PAIR_CODE) == GN_PAIR_CODE);
	}
	read_lights(code);
	for (int i = 0; i < HOMES; i++) {
		struct unit *u = &unit[i];

		say("terminal %d: the light of the Adapter says %s", i, code[i]);
		assert(answer(u, gn_screen_enter(&u->screen, code[i], now()))->status == GN_OK);
		assert(pairing(u, GN_PAIR_DONE) == GN_PAIR_DONE);
		assert(answer(u, gn_screen_ask(&u->screen, GN_PAIR_STOP, now()))->status == GN_OK);
		assert(status(u)->adapters == 1);
	}
}

static struct gn_addr address_of(int i) { return (struct gn_addr){{10, 0, 0, (uint8_t)(i + 1)}}; }

/* Each writes to the other. `pulls`: how often somebody loses power meanwhile. */
static void letters(const char *how, int each, int pulls)
{
	const int64_t from = now();
	static int number;
	const int first = number;
	int written[HOMES] = {0}, told[HOMES] = {0};
	unsigned char got[HOMES][100] = {{0}};
	uint32_t seen_id[HOMES], seen_seq[HOMES] = {0};
	int64_t pull_at = from + 700;
	bool done = false;

	number += 100;
	while (!done) {
		assert(now() - from < 300000);
		done = pulls <= 0;
		for (int i = 0; i < HOMES; i++) {
			struct unit *u = &unit[i];
			char text[32];

			if (written[i] < each) {
				snprintf(text, sizeof(text), "Letter %d of %d", first + written[i], i);
				if (answer(u, gn_screen_send(&u->screen, u->highest, address_of(!i), GN_MSG, false,
							     (const uint8_t *)text, strlen(text), now()))->status == GN_OK) {
					u->highest = u->last.is.seq;
					written[i]++;
				}
			}
			if (answer(u, gn_screen_ask(&u->screen, GN_OUTCOME, now()))->status == GN_OK) {
				assert(u->last.is.outcome.acknowledged);
				told[i]++;
				answer(u, gn_screen_told(&u->screen, u->last.is.outcome.seq, now()));
			}
			if (answer(u, gn_screen_fetch(&u->screen, 0, now()))->status == GN_OK) {
				const struct gn_mail m = u->last.is.mail;
				int what = -1, whose = -1;

				if (m.id != seen_id[i] || m.seq != seen_seq[i]) {
					u->bytes[m.len] = 0;
					assert(sscanf((char *)u->bytes, "Letter %d of %d", &what, &whose) == 2);
					assert(whose == !i && what >= first && what < first + each && !got[i][what - first]++);
					assert(m.trust >= GN_TRUST_FIRST_CONTACT);
					seen_id[i] = m.id;
					seen_seq[i] = m.seq;
				}
				answer(u, gn_screen_remove(&u->screen, m.id, now()));
			}
		}
		for (int i = 0; i < HOMES; i++) {
			done = done && told[i] == each;
			for (int k = 0; k < each; k++) {
				done = done && got[i][k];
			}
		}
		if (pulls > 0 && now() >= pull_at) {
			struct unit *u = &unit[rand() % UNITS];

			if (u->me >= HOMES && rand() % 4) { /* or the capacitor is empty */
				mains(u, false);
				pass(rand() % 4000);
			}
			unplug(u);
			pass(rand() % 1500);
			plug_in(u);
			pull_at = now() + 1000 + rand() % 5000;
			pulls--;
		}
	}
	say("%d letters %s: each there once, and known to be, after %.1f s", 2 * each, how, (double)(now() - from) / 1000);
}

int main(int argc, char **argv)
{
	int64_t failed;

	assert(argc == 3);
	qemu = argv[1];
	dir = argv[2];
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGABRT, give_up);
	signal(SIGTERM, give_up);
	signal(SIGINT, give_up);
	for (int i = 0; i < UNITS; i++) {
		struct unit *u = &unit[i];
		const struct gn_screen_callbacks cb = {u, on_write, on_reply, on_news, on_live, on_other_key, on_silent, on_mismatch};
		char path[300];

		u->me = i;
		u->joined = -1;
		snprintf(path, sizeof(path), "cp %s/%s_emulated.bin %s/flash%d.bin", dir, i < HOMES ? "terminal" : "adapter",
			 dir, i);
		assert(system(path) == 0);
		snprintf(path, sizeof(path), "%s/console%d", dir, i);
		u->listener[0] = listen_at(path);
		snprintf(path, sizeof(path), "%s/air%d", dir, i);
		u->listener[1] = listen_at(path);
		gn_screen_init(&u->screen, &cb, now());
		plug_in(u);
	}
	for (int i = 0; i < HOMES; i++) {
		struct unit *u = &unit[i];

		assert(status(u)->address.b[0] == 0);
		assert(answer(u, gn_screen_set_address(&u->screen, address_of(i), now()))->status == GN_OK);
		pass(1000);
		assert(status(u)->address.b[3] == i + 1 && u->starts == 2);
	}
	say("the Terminals have addresses, and have restarted for that");
	letters("through the mesh", 5, 0);
	pair_all();
	until_links(true);
	assert(unit[0].joined == HOMES && unit[1].joined == HOMES + 1 && unit[HOMES].light && unit[HOMES + 1].light);
	letters("through both Adapters", 5, 0);
	for (int i = HOMES; i < UNITS; i++) { /* its capacitor lasts for some seconds */
		mains(&unit[i], false);
	}
	failed = now();
	until_links(false);
	assert(now() - failed < 2000);
	pass(3000);
	for (int i = HOMES; i < UNITS; i++) {
		assert(!unit[i].light && unit[i].starts == 1);
		unplug(&unit[i]);
	}
	letters("without mains", 5, 0);
	for (int i = HOMES; i < UNITS; i++) {
		plug_in(&unit[i]);
	}
	until_links(true);
	apart = true;
	letters("through the powerline alone", 3, 0);
	apart = false;
	letters("while somebody pulls plugs 5 times", 15, 5);
	for (int i = 0; i < UNITS; i++) {
		say("%s %d has started %u times", i < HOMES ? "terminal" : "adapter", i % HOMES, unit[i].starts);
	}
	say("%u frames on the mesh, of which %u met a radio asleep, %u on links, %u on the powerline with %u collisions", on_mesh, missed,
	    on_links, on_line, collisions);
	say("of their stacks, %u and %u bytes were never used", least_stack[1], least_stack[0]);
	assert(least_stack[0] > 2048 && least_stack[1] > 2048);
	stop_all();
	return 0;
}
