/* SPDX-License-Identifier: GPL-3.0-only */
/* A GD32VF103CBT6, as far as the Terminal's firmware uses it, on a Main Board: its
 * processor (RV32IMAC), and the clocks, pins, UARTs, SPI, timer, interrupts and watchdog as
 * GigaDevice's user manual and Nuclei's Bumblebee manual describe them. The program stops at
 * anything that is not known here, and at uses that would not work on the chip. How long an
 * instruction takes is an estimate; the wires take as long as they do. */
#ifndef CHIP_H
#define CHIP_H
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "parts.h"

#define ROM_SIZE 0x20000u
#define RAM_SIZE 0x8000u
#define RAM_AT 0x20000000u

struct uart {
	uint8_t in[4096]; /* on its way to the chip */
	unsigned head, tail;
	uint64_t next_in, sent_at;
	uint32_t ctl0, baud;
	uint8_t data;
	uint64_t changed_at; /* its clock or its divider */
	bool has, overrun, told;
	unsigned long lost, sent, got, damaged;
	void (*out)(uint8_t byte);
};

static struct {
	uint32_t x[32], pc;
	uint32_t mstatus, mtvec, mepc, mcause, mtval, mscratch, mil, misc_ctl;
	uint32_t reserved_at;
	uint64_t next_event, mtimecmp;
	uint8_t rom[ROM_SIZE], ram[RAM_SIZE];
	uint32_t op[ROM_SIZE / 2 + RAM_SIZE / 2]; /* the same, with short instructions made long */
	struct {
		uint8_t ip, ie, attr, ctl;
	} irq[87];
	uint8_t mth, cfg;
	uint32_t rcu[16], gpio[5][7], afio[8];
	struct {
		uint32_t ctl, addr, stat, at, size;
		uint8_t before[1024];
		uint8_t keys; /* 2: open */
		uint8_t option_keys; /* 2: open */
		uint8_t options[16];
		uint8_t *changing;
		uint32_t wp; /* since the last start, like the next */
		bool locked; /* against JTAG */
		unsigned long option_erases;
		uint64_t busy_until;
		unsigned long erases, words;
	} fmc;
	bool in_boot; /* the bootloader runs */
	struct {
		uint32_t ctl0, ctl1;
		uint64_t ready_at;
		uint8_t in;
		bool full;
	} spi[2];
	struct uart uart[2]; /* USART0 and USART2 */
	struct {
		bool on, open;
		uint32_t psc, rld, psc_new, rld_new;
		uint64_t psc_at, rld_at, bites_at;
		uint64_t fed_at;
	} dog;
	struct {
		uint32_t ctl, sampt, rsq;
		uint64_t on_at, done_at;
		bool calibrated, has;
	} adc;
	struct {
		uint32_t timer, mode, car, dac, value, dma, count, left, to, from;
		bool done;
		uint64_t next;
	} sound;
	unsigned long instructions, resets_by_dog;
	uint64_t slept, slept_slowly;
	bool sleeps, slow; /* 8 MHz from the crystal; `cycles` are of 108 MHz all the same */
	uint64_t mtime, mtime_at, pll_at;
} chip;

static struct {
	const char *name;
	uint32_t base, size, lowest;
} stack[5] = {{"z_main_stack", 0, 0, 0}, {"z_interrupt_stacks", 0, 0, 0}, {"z_idle_stacks", 0, 0, 0}, {"sys_work_q_stack", 0, 0, 0},
	     {"the bootloader's stack", 0, 0, 0}};

/* Of the board; called whenever something changes. */
static void board_pins(void);
static void board_tick(void); /* each millisecond */
static void board_sound(unsigned value, uint32_t takes); /* the converter at PA4, for so many cycles from now on */
static unsigned board_millivolts(unsigned channel); /* at a pin of port A */
static bool board_input(unsigned port, unsigned pin, bool otherwise);
static uint8_t board_display(uint8_t out, uint32_t hz, unsigned mode);

static void fail(const char *why, ...)
{
	va_list list;

	va_start(list, why);
	fprintf(stdout, "STOPPED after %.3f s at pc %08x, ra %08x, sp %08x: ", (double)cycles / 108e6, chip.pc, chip.x[1], chip.x[2]);
	vfprintf(stdout, why, list);
	fprintf(stdout, "\n");
	fflush(stdout);
	va_end(list);
	abort();
}

/* ---------------------------------- clocks -------------------------------- */

/* What the processor's own clock counts: a quarter of its cycles. */
static uint64_t mtime(void)
{
	return chip.mtime + (cycles - chip.mtime_at) / (chip.slow ? 54 : 4);
}

/* When it will have got there. */
static uint64_t mtime_reaches(uint64_t time)
{
	return time <= chip.mtime ? 0 : time - chip.mtime > UINT64_MAX / 64 ? UINT64_MAX :
								     chip.mtime_at + (time - chip.mtime) * (chip.slow ? 54 : 4);
}

static void clocks_check(void);

static void clocks_choose(uint32_t cfg0)
{
	const bool slow = (cfg0 & 3) == 1;

	if (slow != chip.slow) {
		chip.mtime = mtime();
		chip.mtime_at = cycles;
		chip.slow = slow;
		chip.next_event = 0;
	}
	if (slow && !(chip.rcu[0] & 0x10000)) {
		fail("the crystal is not on");
	}
	if (cfg0 & 2 && (!(chip.rcu[0] & 0x01000000) || cycles < chip.pll_at)) {
		fail("the PLL is not ready");
	}
	if (slow && chip.adc.ctl & 1) {
		fail("the ADC is on in a nap");
	}
	if (cfg0 & 2) {
		clocks_check();
	} else if (cfg0 & 0xF0) {
		fail("8 MHz are divided");
	}
	if (chip.sound.timer & 1) {
		fail("the clock changes in the middle of a sound");
	}
	for (unsigned n = 0; n < 2; n++) {
		chip.uart[n].changed_at = cycles;
		if (cycles < chip.uart[n].sent_at) {
			fail("USART%u: its clock changes in the middle of a byte", 2 * n);
		}
	}
}

static void clocks_check(void)
{
	const uint32_t cfg0 = chip.rcu[1], cfg1 = chip.rcu[11];
	const unsigned times = (cfg0 >> 18 & 15) | (cfg0 >> 29 & 1) << 4;
	/* 8 MHz crystal, PREDV0 from the crystal, and the PLL from that. */
	const double hz = 8e6 / ((cfg1 & 15) + 1) * (times < 15 ? times + 2 : times + 1);

	if ((cfg0 & 3) != 2) {
		fail("the processor does not run from the PLL");
	}
	if (cfg1 & 0x10000 || !(cfg0 & 0x10000) || hz != 108e6 || (cfg0 >> 8 & 7) != 4 || (cfg0 >> 4 & 15)) {
		fail("clocks: %.1f MHz, CFG0 %08x, CFG1 %08x", hz / 1e6, cfg0, cfg1);
	}
}

static uint32_t apb2(void)
{
	const unsigned psc = chip.rcu[1] >> 11 & 7;

	return (chip.slow ? 8000000u : 108000000u) >> (psc < 4 ? 0 : psc - 3);
}

static uint32_t apb1(void)
{
	const unsigned psc = chip.rcu[1] >> 8 & 7;

	return (chip.slow ? 8000000u : 108000000u) >> (psc < 4 ? 0 : psc - 3);
}

static void needs_clock(unsigned bus, unsigned bit)
{
	if (!(chip.rcu[bus == 2 ? 6 : 7] >> bit & 1)) {
		fail("bit %u of APB%uEN is not set", bit, bus);
	}
}

/* ------------------------------- its own flash ---------------------------- */

#define ROM_AT 0x08000000u
#define BOOT_SIZE 0x5000u

static void options_change(uint32_t at, uint32_t size, uint64_t takes)
{
	if (!(chip.rcu[0] & 1)) {
		fail("the flash needs the 8 MHz oscillator");
	}
	chip.fmc.changing = chip.fmc.options + at;
	chip.fmc.size = size;
	memcpy(chip.fmc.before, chip.fmc.options + at, size);
	chip.fmc.busy_until = cycles + takes;
}

static uint8_t option_byte(unsigned i)
{
	const uint8_t *const p = chip.fmc.options + 2 * i;

	return (p[0] ^ p[1]) == 0xFF ? p[0] : 0xFF;
}

static void options_load(void)
{
	chip.fmc.locked = option_byte(0) != 0xA5;
	chip.fmc.wp = (uint32_t)option_byte(7) << 24 | (uint32_t)option_byte(6) << 16 | (uint32_t)option_byte(5) << 8 |
		      option_byte(4);
}

static void options_factory(void)
{
	for (unsigned i = 0; i < 8; i++) {
		chip.fmc.options[2 * i] = i ? 0xFF : 0xA5;
		chip.fmc.options[2 * i + 1] = i ? 0 : 0x5A;
	}
}

static void option_program(uint32_t at, unsigned size, uint32_t v)
{
	uint8_t *const p = chip.fmc.options + at;

	if (chip.fmc.keys != 2 || chip.fmc.option_keys != 2 || !(chip.fmc.ctl & 0x10) || size != 2) {
		fail("writes %u option bytes to %u without having asked", size, at);
	}
	if (p[0] != 0xFF || p[1] != 0xFF) {
		fail("option byte %u is written without having been erased", at);
	}
	if (!at && chip.fmc.locked && (v & 0xFF) == 0xA5) {
		fail("taking the lock away makes the chip erase everything");
	}
	options_change(at, 2, 4050 + rnd(5200));
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)~v;
}

static void fmc_changes(uint32_t at, uint32_t size, uint64_t takes)
{
	if (!(chip.fmc.wp >> ((at - ROM_AT) / 4096 & 31) & 1)) {
		fail("%08x in flash is protected", at);
	}
	if (at - ROM_AT < BOOT_SIZE || at - ROM_AT >= ROM_SIZE) {
		fail("%08x in flash is changed", at);
	}
	if (!(chip.rcu[0] & 1)) {
		fail("the flash needs the 8 MHz oscillator");
	}
	chip.fmc.at = at - ROM_AT;
	chip.fmc.changing = chip.rom + chip.fmc.at;
	chip.fmc.size = size;
	memcpy(chip.fmc.before, chip.rom + chip.fmc.at, size);
	chip.fmc.busy_until = cycles + takes;
	memset(chip.op + chip.fmc.at / 2 - 1, 0, (size / 2 + 1) * sizeof(chip.op[0]));
}

static void fmc_program(uint32_t at, unsigned size, uint32_t v)
{
	uint32_t old = 0;

	if (chip.fmc.keys != 2 || !(chip.fmc.ctl & 1) || size < 2) {
		fail("writes %u bytes to %08x in flash without having asked", size, at);
	}
	fmc_changes(at, size, 4050 + rnd(5200)); /* 37.5 to 86 us */
	memcpy(&old, chip.rom + chip.fmc.at, size);
	if (old != (size == 4 ? UINT32_MAX : 0xFFFF)) {
		fail("%08x in flash is written without having been erased", at);
	}
	memcpy(chip.rom + chip.fmc.at, &v, size);
	chip.fmc.words++;
}

static uint32_t fmc_access(uint32_t at, bool write, uint32_t v)
{
	switch (at) {
	case 0x04:
		if (!write || v != (chip.fmc.keys == 0 ? 0x45670123 : 0xCDEF89AB) || chip.fmc.keys > 1) {
			fail("the flash gets a wrong key");
		}
		chip.fmc.keys++;
		return 0;
	case 0x08:
		if (!write || chip.fmc.keys != 2 || chip.fmc.option_keys > 1 ||
		    v != (chip.fmc.option_keys == 0 ? 0x45670123 : 0xCDEF89AB)) {
			fail("the option bytes get a wrong key");
		}
		chip.fmc.option_keys++;
		return 0;
	case 0x1C:
		return (uint32_t)chip.fmc.locked << 1;
	case 0x20:
		return chip.fmc.wp;
	case 0x0C:
		if (write) {
			chip.fmc.stat &= ~v;
		}
		return chip.fmc.stat | (cycles < chip.fmc.busy_until);
	case 0x10:
		if (write) {
			if (chip.fmc.keys != 2 || v & ~0x2F3u || (v & 0x33 & ((v & 0x33) - 1)) ||
			    (v & 0x200 && chip.fmc.option_keys != 2) || cycles < chip.fmc.busy_until) {
				fail("FMC_CTL gets %08x", v);
			}
			chip.fmc.ctl = v & 0x33;
			if (!(v & 0x200)) {
				chip.fmc.option_keys = 0;
			}
			if (v & 0x40 && v & 0x20) {
				if (chip.fmc.option_keys != 2) {
					fail("the option bytes are erased without having asked");
				}
				options_change(0, 16, 45 * MS + rnd(20 * MS));
				memset(chip.fmc.options, 0xFF, 16);
				chip.fmc.option_erases++;
			} else if (v & 0x40) {
				if (!(v & 2)) {
					fail("the flash is told to start with nothing");
				}
				fmc_changes(chip.fmc.addr & ~1023u, 1024, 45 * MS + rnd(20 * MS));
				memset(chip.rom + chip.fmc.at, 0xFF, 1024);
				chip.fmc.erases++;
			}
			chip.fmc.keys = v & 0x80 ? 0 : 2;
		}
		return chip.fmc.ctl | (chip.fmc.option_keys == 2 ? 0x200 : 0) | (chip.fmc.keys != 2 ? 0x80 : 0);
	case 0x14:
		if (write) {
			chip.fmc.addr = v;
		}
		return chip.fmc.addr;
	default:
		return 0;
	}
}

/* ----------------------------------- pins --------------------------------- */

static unsigned pin_mode(unsigned port, unsigned pin)
{
	return chip.gpio[port][pin / 8] >> pin % 8 * 4 & 15;
}

static bool pin_high(unsigned port, unsigned pin) /* driven, or let go */
{
	const unsigned mode = pin_mode(port, pin);

	return !(mode & 3) || mode & 8 || chip.gpio[port][3] >> pin & 1;
}

/* ----------------------------------- SPI ---------------------------------- */

static uint8_t spi_exchange(unsigned n, uint8_t out)
{
	const uint32_t ctl = chip.spi[n].ctl0;
	const unsigned port = n, sck = n ? 13 : 5;
	const uint32_t hz = (n ? 54000000u : apb2()) >> ((ctl >> 3 & 7) + 1);
	uint8_t in = 0xFF;
	unsigned selected = 0;

	needs_clock(n ? 1 : 2, n ? 14 : 12);
	if (chip.slow) {
		fail("SPI%u is used in a nap", n);
	}
	if ((ctl & 0x344) != 0x344 || ctl & 0x880) {
		fail("SPI%u: CTL0 %08x", n, ctl);
	}
	if (pin_mode(port, sck) != 11 || pin_mode(port, sck + 2) != 11 || (pin_mode(port, sck + 1) & 3)) {
		fail("SPI%u: its pins are not set up for its speed: %u, %u, %u", n, pin_mode(port, sck), pin_mode(port, sck + 1), pin_mode(port, sck + 2));
	}
	if (cycles < chip.spi[n].ready_at) {
		fail("SPI%u: a byte before the last one was out", n);
	}
	chip.spi[n].ready_at = cycles + 108000000ull * 8 / hz;
	if (n) {
		return board_display(out, hz, ctl & 3);
	}
	if (ctl & 3) {
		fail("SPI0: mode %u", ctl & 3);
	}
	if (!pin_high(0, 0)) {
		selected++;
		in = flash_byte(out);
		if (hz > 50000000) {
			fail("flash: too fast");
		}
	}
	if (!pin_high(0, 1)) {
		selected++;
		in = sram_byte(out);
		if (hz > 20000000) {
			fail("memory: too fast");
		}
	}
	if (!pin_high(0, 2)) {
		selected++;
		in = sd_byte(out);
		if (hz > (sd.ready ? 25000000u : 422000u)) {
			fail("card: too fast, %u", hz);
		}
	} else {
		sd.clocks += 8;
	}
	if (selected > 1) {
		fail("SPI0: %u chips are selected", selected);
	}
	return in;
}

/* ----------------------------------- UART --------------------------------- */

#define BYTE_TIME (108000000ull * 10 / 115200)

static void uart_send_in(unsigned n, uint8_t byte)
{
	struct uart *u = &chip.uart[n];

	if (u->head - u->tail == sizeof(u->in)) {
		return;
	}
	if (u->head == u->tail && u->next_in < cycles + BYTE_TIME) {
		u->next_in = cycles + BYTE_TIME;
	}
	u->in[u->head++ % sizeof(u->in)] = byte;
	if (u->next_in < chip.next_event) {
		chip.next_event = u->next_in;
	}
}

static void uart_run(unsigned n)
{
	struct uart *u = &chip.uart[n];

	while (u->head != u->tail && cycles >= u->next_in) {
		uint8_t byte = u->in[u->tail++ % sizeof(u->in)];

		u->next_in += BYTE_TIME;
		if ((u->ctl0 & 0x2004) != 0x2004) {
			continue; /* it does not listen yet */
		}
		if (cycles < u->changed_at + BYTE_TIME || abs((int)((n ? apb1() : apb2()) / u->baud) - 115200) > 1200) {
			byte = (uint8_t)rnd(256);
			u->damaged++;
		}
		if (u->has) {
			u->overrun = true;
			u->lost++;
			continue;
		}
		u->has = true;
		u->data = byte;
		u->got++;
	}
}

static uint32_t uart_access(unsigned n, uint32_t at, bool write, uint32_t v)
{
	struct uart *u = &chip.uart[n];

	needs_clock(n ? 1 : 2, n ? 18 : 14);
	switch (at) {
	case 0:
		u->told = u->overrun;
		return (u->has ? 0x20u : 0) | (u->overrun ? 8u : 0) | (cycles + BYTE_TIME >= u->sent_at ? 0x80u : 0) |
		       (cycles >= u->sent_at ? 0x40u : 0);
	case 4:
		if (write) {
			const uint32_t clock = n ? apb1() : apb2();

			if ((u->ctl0 & 0x2008) != 0x2008 || u->ctl0 & 0x1400 || (pin_mode(n ? 1 : 0, n ? 10 : 9) & 12) != 8) {
				fail("USART%u is not set up to send", n * 2);
			}
			if (abs((int)(clock / u->baud) - 115200) > 1200) {
				fail("USART%u: %u baud", n * 2, clock / u->baud);
			}
			if (cycles + BYTE_TIME < u->sent_at) {
				fail("USART%u: a byte is sent over the last one", n * 2);
			}
			u->sent_at = (u->sent_at > cycles ? u->sent_at : cycles) + BYTE_TIME;
			u->sent++;
			if (u->out) {
				u->out((uint8_t)v);
			}
			return 0;
		}
		u->has = false;
		u->overrun = u->overrun && !u->told; /* only if the status was read with it in there */
		return u->data;
	case 8:
		if (write) {
			u->baud = v;
			u->changed_at = cycles;
		}
		return u->baud;
	case 12:
		if (write) {
			u->ctl0 = v;
			if (v & 0xC0) {
				fail("USART%u: interrupts of sending are not known here", n * 2);
			}
		}
		return u->ctl0;
	default:
		return 0;
	}
}

/* --------------------------------- watchdog ------------------------------- */

static uint64_t longest_turn;

#define DOG_CLOCK 2700u /* cycles: 40 kHz */

static void dog_reload(void)
{
	const uint32_t rld = cycles >= chip.dog.rld_at ? chip.dog.rld_new : chip.dog.rld;
	const uint32_t psc = cycles >= chip.dog.psc_at ? chip.dog.psc_new : chip.dog.psc;

	chip.dog.rld = rld;
	chip.dog.bites_at = cycles + (uint64_t)(rld + 1) * DOG_CLOCK * (4u << (psc < 6 ? psc : 6));
}

/* A new value needs five of its own clocks, which only run when it is on. */
static uint32_t dog_access(uint32_t at, bool write, uint32_t v)
{
	if (write && at == 0) {
		chip.dog.open = v == 0x5555;
		if (v == 0xCCCC) {
			chip.dog.on = true;
			chip.dog.rld = chip.dog.rld_new = chip.dog.rld_new ? chip.dog.rld_new : 0xFFF;
			dog_reload();
		} else if (v == 0xAAAA) {
			dog_reload();
			if (chip.dog.fed_at && cycles - chip.dog.fed_at > longest_turn) {
				longest_turn = cycles - chip.dog.fed_at;
			}
			chip.dog.fed_at = cycles;
		}
	} else if (write && at == 4) {
		if (!chip.dog.open || !chip.dog.on) {
			fail("watchdog: its divider cannot be written now");
		}
		chip.dog.psc_new = v;
		chip.dog.psc_at = cycles + 5 * DOG_CLOCK;
	} else if (write && at == 8) {
		if (!chip.dog.open || !chip.dog.on) {
			fail("watchdog: its time cannot be written now");
		}
		chip.dog.rld_new = v;
		chip.dog.rld_at = cycles + 5 * DOG_CLOCK;
	} else if (at == 12) {
		return (cycles < chip.dog.psc_at) | (uint32_t)(cycles < chip.dog.rld_at) << 1;
	}
	return 0;
}

/* ------------------------------ analogue inputs --------------------------- */

static uint32_t adc_access(uint32_t at, bool write, uint32_t v)
{
	const unsigned psc = (chip.rcu[1] >> 14 & 3) | (chip.rcu[1] >> 28 & 1) << 2;
	const uint32_t hz = apb2() / (psc == 7 ? 16 : psc == 5 ? 12 : psc < 4 ? 2 * psc + 2 : 4 * psc - 8);
	const uint64_t clock = 108000000 / hz;
	static uint16_t value;

	needs_clock(2, 9);
	switch (at) {
	case 0x00:
		return write ? 0 : (uint32_t)(chip.adc.has && cycles >= chip.adc.done_at) << 1;
	case 0x08:
		if (!write) {
			return chip.adc.ctl & ~0xCu;
		}
		if (hz > 14000000) {
			fail("ADC: its clock is %u Hz", hz);
		}
		if (v & 1 && !(chip.adc.ctl & 1)) {
			chip.adc.on_at = cycles;
			chip.adc.calibrated = false;
		} else if (v & 1 && v == chip.adc.ctl && !(v & 0x400000)) {
			fail("ADC: this would start it by itself");
		}
		if (v & 4) {
			if (cycles < chip.adc.on_at + 14 * clock) {
				fail("ADC: calibrated too soon after it was switched on");
			}
			chip.adc.calibrated = true;
		}
		chip.adc.ctl = v & ~0x40000Cu;
		if (v & 0x400000) {
			const unsigned channel = chip.adc.rsq & 31;

			if ((v & 0x1E0001) != 0x1E0001 || !chip.adc.calibrated || channel > 7 || pin_mode(0, channel)) {
				fail("ADC: is not ready: CTL1 %08x, channel %u", v, channel);
			}
			if ((chip.adc.sampt >> 3 * channel & 7) != 7) {
				fail("ADC: too fast for the resistors on the board");
			}
			value = (uint16_t)(board_millivolts(channel) * 4096 / 3300);
			chip.adc.done_at = cycles + 252 * clock;
			chip.adc.has = true;
		}
		return 0;
	case 0x10:
		chip.adc.sampt = write ? v : chip.adc.sampt;
		return chip.adc.sampt;
	case 0x34:
		chip.adc.rsq = write ? v : chip.adc.rsq;
		return chip.adc.rsq;
	case 0x4C:
		if (!chip.adc.has || cycles < chip.adc.done_at) {
			fail("ADC: read before it is done");
		}
		chip.adc.has = false;
		return value;
	default:
		fail("ADC: register %02x", at);
	}
}

/* ----------------------------------- sound -------------------------------- */

/* TIMER5, the converter, and the channel of DMA1 that serves it. */
static uint32_t sound_access(uint32_t at, bool write, uint32_t v)
{
	uint32_t *r = NULL;

	chip.next_event = 0;
	switch (at) {
	case 0x40001000:
	case 0x40001004:
	case 0x4000102C:
		needs_clock(1, 4);
		r = at == 0x40001000 ? &chip.sound.timer : at == 0x40001004 ? &chip.sound.mode : &chip.sound.car;
		if (write && r == &chip.sound.timer && v & 1 && !(*r & 1)) {
			chip.sound.next = cycles + chip.sound.car + 1;
		}
		break;
	case 0x40007400:
	case 0x40007408:
		needs_clock(1, 29);
		r = at == 0x40007400 ? &chip.sound.dac : &chip.sound.value;
		break;
	case 0x40020404:
	case 0x40020430:
	case 0x40020434:
	case 0x40020438:
	case 0x4002043C:
		if (!(chip.rcu[5] >> 1 & 1)) {
			fail("DMA1 has no clock");
		}
		if (at == 0x40020404) {
			chip.sound.done = chip.sound.done && !(write && v & 0x300);
			return 0;
		}
		if (write && at != 0x40020430 && chip.sound.dma & 1) {
			fail("DMA1: changed while it is on");
		}
		if (at == 0x40020430 && write && v & 1 && (v != 0x6B3 || chip.sound.to != 0x40007408 || !chip.sound.count)) {
			fail("DMA1: %08x, to %08x", v, chip.sound.to);
		}
		r = at == 0x40020430 ? &chip.sound.dma : at == 0x40020434 ? &chip.sound.count :
		    at == 0x40020438 ? &chip.sound.to : &chip.sound.from;
		chip.sound.left = write && at == 0x40020434 ? v : chip.sound.left;
		break;
	default:
		fail("sound: register %08x", at);
	}
	if (write) {
		*r = v;
	}
	return *r;
}

static void sound_run(void)
{
	while (chip.sound.timer & 1 && cycles >= chip.sound.next) {
		uint16_t value;
		const uint32_t at = chip.sound.from + 2 * (chip.sound.count - chip.sound.left) - RAM_AT;

		if (chip.sound.mode != 0x20 || (chip.sound.dac & 0xFFFF) != 0x1005 || !(chip.sound.dma & 1) ||
		    pin_mode(0, 4) || at >= RAM_SIZE) {
			fail("sound: not set up: %08x, %08x, %08x", chip.sound.mode, chip.sound.dac, chip.sound.dma);
		}
		board_sound(chip.sound.value & 0xFFF, chip.sound.car + 1);
		memcpy(&value, chip.ram + at, 2);
		chip.sound.value = value;
		if (!--chip.sound.left) {
			chip.sound.left = chip.sound.count;
			chip.sound.done = true;
		}
		chip.sound.next += chip.sound.car + 1;
	}
}

/* -------------------------------- interrupts ------------------------------ */

static unsigned irq_level(unsigned i)
{
	const unsigned bits = chip.cfg >> 1 & 15;

	return bits ? (chip.irq[i].ctl | 0xFFu >> bits) & 0xFF : 255;
}

static bool irq_line(unsigned i)
{
	switch (i) {
	case 7:
		return mtime() >= chip.mtimecmp;
	case 56:
	case 58:
		return chip.uart[i == 58].ctl0 & 0x20 && (chip.uart[i == 58].has || chip.uart[i == 58].overrun);
	case 77:
		return chip.sound.done && chip.sound.dma & 2;
	default:
		return false;
	}
}

/* The one that would come next if the level was `above`, or 0. */
static unsigned irq_next(unsigned above)
{
	static const uint8_t known[] = {7, 56, 58, 77};
	unsigned best = 0;

	for (unsigned k = 0; k < sizeof(known); k++) {
		const unsigned i = known[k];

		if (chip.irq[i].ie & 1 && irq_line(i) && irq_level(i) > above && irq_level(i) > chip.mth &&
		    (!best || chip.irq[i].ctl >= chip.irq[best].ctl)) {
			best = i;
		}
	}
	return best;
}

static void reset(void);

static void events(void)
{
	static uint64_t next_ms;

	if (cycles >= next_ms || next_ms > cycles + MS) {
		next_ms = cycles + MS;
		board_tick();
	}
	uart_run(0);
	uart_run(1);
	sound_run();
	if (chip.dog.on && cycles >= chip.dog.bites_at) {
		chip.resets_by_dog++;
		reset();
	}
	uint64_t next = next_ms;

	for (unsigned i = 0; i < 2; i++) {
		if (chip.uart[i].head != chip.uart[i].tail && chip.uart[i].next_in < next) {
			next = chip.uart[i].next_in;
		}
	}
	const uint64_t timer = mtime_reaches(chip.mtimecmp);

	if (timer > cycles && timer < next) {
		next = timer;
	}
	if (chip.sound.timer & 1 && chip.sound.next < next) {
		next = chip.sound.next;
	}
	chip.next_event = next;
	if (chip.mstatus & 8 || chip.sleeps) {
		const unsigned i = irq_next(chip.mstatus & 8 ? chip.mil : 0);

		if (!i) {
			return;
		}
		chip.sleeps = false;
		if (!(chip.mstatus & 8)) {
			return; /* it wakes up, but the interrupt has to wait */
		}
		chip.mepc = chip.pc;
		chip.mcause = 0xB8000000u | chip.mil << 16 | i; /* it was on, in machine mode */
		chip.mstatus = (chip.mstatus & ~8u) | 0x1880;
		chip.mil = irq_level(i);
		if ((chip.mtvec & 63) != 3) {
			fail("mtvec is %08x", chip.mtvec);
		}
		chip.pc = chip.mtvec & ~63u;
	}
}

/* ---------------------------------- memory -------------------------------- */

/* Bits of APB2RST and APB1RST. */
static void devices_reset(uint32_t apb2, uint32_t apb1)
{
	for (unsigned i = 0; i < 5; i++) {
		if (apb2 >> (2 + i) & 1) {
			memset(chip.gpio[i], 0, sizeof(chip.gpio[i]));
			chip.gpio[i][0] = chip.gpio[i][1] = 0x44444444;
		}
	}
	if (apb2 >> 12 & 1) {
		memset(&chip.spi[0], 0, sizeof(chip.spi[0]));
	}
	if (apb1 >> 14 & 1) {
		memset(&chip.spi[1], 0, sizeof(chip.spi[1]));
	}
	board_pins();
}

static uint32_t device(uint32_t at, unsigned size, bool write, uint32_t v)
{
	const uint32_t offset = at & 0x3FF;

	if (at >= 0xD2001000 && at < 0xD2001000 + sizeof(chip.irq)) {
		uint8_t *p = (uint8_t *)chip.irq + (at - 0xD2001000);
		uint32_t old = 0;

		memcpy(&old, p, size);
		if (write) {
			memcpy(p, &v, size);
			chip.next_event = 0;
		}
		return old;
	}
	if (at >= 0xD2001000 && at < 0xD2010000) {
		return 0; /* Zephyr clears four times as many as there is room for */
	}
	if (at >= 0xD2000000 && at < 0xD2001000) {
		if (write && at == 0xD2000000) {
			chip.cfg = (uint8_t)v;
		} else if (write && at == 0xD200000B) {
			chip.mth = (uint8_t)v;
		}
		return at == 0xD2000000 ? chip.cfg : at == 0xD2000004 ? 4u << 21 | 87 : at == 0xD200000B ? chip.mth : 0;
	}
	if (size != 4 && at < 0x40000000) {
		fail("access to %08x", at);
	}
	switch (at & ~0x3FFu) {
	case 0xD1000000:
		if (write && (at == 0xD1000008 || at == 0xD100000C)) {
			const unsigned shift = at == 0xD100000C ? 32 : 0;

			chip.mtimecmp = (chip.mtimecmp & ~(0xFFFFFFFFull << shift)) | (uint64_t)v << shift;
			chip.next_event = 0;
			return 0;
		}
		if (at <= 0xD1000004 && !write) {
			return (uint32_t)(mtime() >> (at & 4 ? 32 : 0));
		}
		break;
	case 0x40021000:
		if (offset < 64) {
			uint32_t *r = &chip.rcu[offset / 4];

			if (write) {
				const bool changes = offset == 4 && (*r ^ v) & 0x203F3FF3; /* and not only the ADC's */

				if (offset == 0 && v & ~*r & 0x01000000) {
					chip.pll_at = cycles + 200 * (MS / 1000);
				}
				if (offset == 0 && !chip.slow && (chip.rcu[1] & 3) == 2 && !(v & 0x01000000)) {
					fail("the PLL is switched off, but in use");
				}
				*r = v;
				if (changes && (v & 3 || chip.slow)) {
					clocks_choose(v);
				}
				if (offset == 12 || offset == 16) {
					devices_reset(offset == 12 ? v : 0, offset == 16 ? v : 0);
				}
			}
			/* Everything that is switched on is ready at once, but the PLL. */
			return offset == 0 ? ((*r & 0x15010001) * 3 | (*r & ~0x3F030003u)) &
							     ~(cycles < chip.pll_at ? 0x02000000u : 0u)
			       : offset == 4 ? (*r & ~12u) | (*r & 3) << 2 : *r;
		}
		break;
	case 0x40022000:
		return fmc_access(offset, write, v);
	case 0x40010000:
		if (write) {
			chip.afio[offset / 4 % 8] = v;
		}
		return chip.afio[offset / 4 % 8];
	case 0x40010800:
	case 0x40010C00:
	case 0x40011000:
	case 0x40011400:
	case 0x40011800: {
		const unsigned port = (at - 0x40010800) >> 10;
		uint32_t *r = chip.gpio[port];

		needs_clock(2, port + 2);
		if (!write) {
			if (offset == 8) {
				uint32_t in = 0;

				for (unsigned i = 0; i < 16; i++) {
					in |= (uint32_t)board_input(port, i, pin_high(port, i)) << i;
				}
				board_pins();
				return port == 1 && !ds3231_sda(NULL) ? in & ~0x80u : in;
			}
			return r[offset / 4 % 7];
		}
		if (offset == 0x10) {
			r[3] = (r[3] & ~(v >> 16)) | (v & 0xFFFF);
		} else if (offset == 0x14) {
			r[3] &= ~v;
		} else {
			r[offset / 4 % 7] = v;
		}
		board_pins();
		return 0;
	}
	case 0x40001000:
	case 0x40007400:
	case 0x40020400:
		return sound_access(at, write, v);
	case 0x40012400:
		return adc_access(offset, write, v);
	case 0x40013000:
	case 0x40003800: {
		const unsigned n = (at & ~0x3FFu) == 0x40003800;

		needs_clock(n ? 1 : 2, n ? 14 : 12);
		if (offset == 0 || offset == 4) {
			uint32_t *r = offset ? &chip.spi[n].ctl1 : &chip.spi[n].ctl0;

			if (write) {
				*r = v;
			}
			return *r;
		}
		if (offset == 8) {
			const bool done = cycles >= chip.spi[n].ready_at;

			return write ? 0 : done ? 2u | chip.spi[n].full : 0x80;
		}
		if (offset == 12 && write) {
			if (chip.spi[n].full) {
				fail("SPI%u: a byte has not been taken", n);
			}
			chip.spi[n].in = spi_exchange(n, (uint8_t)v);
			chip.spi[n].full = true;
			return 0;
		}
		if (offset == 12) {
			chip.spi[n].full = false;
			return chip.spi[n].in;
		}
		break;
	}
	case 0x40013800:
	case 0x40004800: {
		const uint32_t old = uart_access((at & ~0x3FFu) == 0x40004800, offset, write, v);

		chip.next_event = 0;
		return old;
	}
	case 0x40003000: {
		const uint32_t old = dog_access(offset, write, v);

		return old;
	}
	default:
		break;
	}
	fail("%s %08x, %u bytes", write ? "writes to" : "reads from", at, size);
}

static uint32_t load(uint32_t at, unsigned size)
{
	uint32_t v = 0;

	if (at & (size - 1)) {
		fail("reads %u bytes from %08x", size, at);
	}
	if (at - RAM_AT < RAM_SIZE) {
		memcpy(&v, chip.ram + (at - RAM_AT), size);
	} else if (at - 0x08000000u < ROM_SIZE) {
		memcpy(&v, chip.rom + (at - 0x08000000u), size);
	} else if (at - 0x1FFFF800u < 16) {
		memcpy(&v, chip.fmc.options + (at - 0x1FFFF800u), size);
	} else {
		v = device(at, size, false, 0);
	}
	return v;
}

static void store(uint32_t at, unsigned size, uint32_t v)
{
	if (at & (size - 1)) {
		fail("writes %u bytes to %08x", size, at);
	}
	if (at - RAM_AT < RAM_SIZE) {
		memcpy(chip.ram + (at - RAM_AT), &v, size);
	} else if (at - ROM_AT < ROM_SIZE) {
		fmc_program(at, size, v);
	} else if (at - 0x1FFFF800u < 16) {
		option_program(at - 0x1FFFF800u, size, v);
	} else {
		device(at, size, true, v);
	}
}

/* -------------------------------- processor ------------------------------- */

static uint32_t bits(uint32_t v, unsigned high, unsigned low)
{
	return v >> low & ((2u << (high - low)) - 1);
}

static uint32_t i_type(int32_t imm, unsigned rs1, unsigned f3, unsigned rd, unsigned op)
{
	return (uint32_t)imm << 20 | rs1 << 15 | f3 << 12 | rd << 7 | op;
}

static uint32_t s_type(uint32_t imm, unsigned rs2, unsigned rs1)
{
	return imm >> 5 << 25 | rs2 << 20 | rs1 << 15 | 2 << 12 | (imm & 31) << 7 | 0x23;
}

static uint32_t r_type(unsigned f7, unsigned rs2, unsigned rs1, unsigned f3, unsigned rd)
{
	return f7 << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | rd << 7 | 0x33;
}

static uint32_t jump(int32_t imm, unsigned rd)
{
	const uint32_t i = (uint32_t)imm;

	return bits(i, 20, 20) << 31 | bits(i, 10, 1) << 21 | bits(i, 11, 11) << 20 | bits(i, 19, 12) << 12 | rd << 7 | 0x6F;
}

static int32_t sign(uint32_t v, unsigned bit)
{
	return (int32_t)(v << (31 - bit)) >> (31 - bit);
}

/* A short instruction as the long one it stands for; 0 if it is none. */
static uint32_t longer(uint32_t c)
{
	const unsigned rd = bits(c, 11, 7), rs2 = bits(c, 6, 2), a = 8 + bits(c, 9, 7), b = 8 + bits(c, 4, 2);
	const int32_t imm6 = sign(bits(c, 12, 12) << 5 | bits(c, 6, 2), 5);

	switch ((c & 3) << 3 | c >> 13) {
	case 0: {
		const uint32_t imm = bits(c, 12, 11) << 4 | bits(c, 10, 7) << 6 | bits(c, 6, 6) << 2 | bits(c, 5, 5) << 3;

		return imm ? i_type((int32_t)imm, 2, 0, b, 0x13) : 0;
	}
	case 2:
		return i_type((int32_t)(bits(c, 12, 10) << 3 | bits(c, 6, 6) << 2 | bits(c, 5, 5) << 6), a, 2, b, 3);
	case 6:
		return s_type(bits(c, 12, 10) << 3 | bits(c, 6, 6) << 2 | bits(c, 5, 5) << 6, b, a);
	case 8:
		return i_type(imm6, rd, 0, rd, 0x13);
	case 9:
	case 13:
		return jump(sign(bits(c, 12, 12) << 11 | bits(c, 11, 11) << 4 | bits(c, 10, 9) << 8 | bits(c, 8, 8) << 10 |
					 bits(c, 7, 7) << 6 | bits(c, 6, 6) << 7 | bits(c, 5, 3) << 1 | bits(c, 2, 2) << 5, 11),
			    (c >> 13) == 1);
	case 10:
		return i_type(imm6, 0, 0, rd, 0x13);
	case 11:
		if (rd == 2) {
			return i_type(sign(bits(c, 12, 12) << 9 | bits(c, 6, 6) << 4 | bits(c, 5, 5) << 6 | bits(c, 4, 3) << 7 |
						   bits(c, 2, 2) << 5, 9), 2, 0, 2, 0x13);
		}
		return imm6 ? (uint32_t)imm6 << 12 | rd << 7 | 0x37 : 0;
	case 12:
		switch (bits(c, 11, 10)) {
		case 0:
			return i_type((int32_t)bits(c, 6, 2), a, 5, a, 0x13);
		case 1:
			return i_type((int32_t)(bits(c, 6, 2) | 0x400), a, 5, a, 0x13);
		case 2:
			return i_type(imm6, a, 7, a, 0x13);
		default:
			return bits(c, 12, 12) ? 0 : r_type(bits(c, 6, 5) ? 0 : 0x20, b, a, (const unsigned[]){0, 4, 6, 7}[bits(c, 6, 5)], a);
		}
	case 14:
	case 15: {
		const uint32_t i = (uint32_t)sign(bits(c, 12, 12) << 8 | bits(c, 11, 10) << 3 | bits(c, 6, 5) << 6 |
							  bits(c, 4, 3) << 1 | bits(c, 2, 2) << 5, 8);

		return bits(i, 12, 12) << 31 | bits(i, 10, 5) << 25 | a << 15 | (c >> 13 & 1) << 12 | bits(i, 4, 1) << 8 |
		       bits(i, 11, 11) << 7 | 0x63;
	}
	case 16:
		return i_type((int32_t)rs2, rd, 1, rd, 0x13);
	case 18:
		return i_type((int32_t)(bits(c, 12, 12) << 5 | bits(c, 6, 4) << 2 | bits(c, 3, 2) << 6), 2, 2, rd, 3);
	case 20:
		if (!rs2) {
			return !rd ? 0x00100073 : i_type(0, rd, 0, bits(c, 12, 12), 0x67);
		}
		return r_type(0, rs2, bits(c, 12, 12) ? rd : 0, 0, rd);
	case 22:
		return s_type(bits(c, 12, 9) << 2 | bits(c, 8, 7) << 6, rs2, 2);
	default:
		return 0;
	}
}

static int stack_of(uint32_t sp)
{
	for (int i = chip.in_boot ? 4 : 0; i < (chip.in_boot ? 5 : 4); i++) {
		if (sp > stack[i].base && sp <= stack[i].base + stack[i].size) {
			return i;
		}
	}
	return -1;
}

static void stack_moves(uint32_t from, uint32_t to, bool loaded)
{
	const bool grows = to < from && !loaded;
	int i = stack_of(from);

	i = grows && i >= 0 && to >= stack[i].base ? i : stack_of(to);
	if (i < 0 || (grows && stack_of(from) != i)) {
		fail("a stack is full: from %08x to %08x", from, to);
	}
	if (to < stack[i].lowest) {
		stack[i].lowest = to;
	}
}

static uint32_t *csr(unsigned n)
{
	static uint32_t zero;

	switch (n) {
	case 0x300:
		return &chip.mstatus;
	case 0x305:
		return &chip.mtvec;
	case 0x340:
		return &chip.mscratch;
	case 0x341:
		return &chip.mepc;
	case 0x342:
		return &chip.mcause;
	case 0x343:
		return &chip.mtval;
	case 0x7D0:
		return &chip.misc_ctl;
	case 0x307: /* mtvt: never written by Zephyr, and only for differences */
	case 0x304: /* mie and mip: nothing with this interrupt controller */
	case 0x344:
	case 0x320: /* counters */
	case 0xF14:
		zero = 0;
		return &zero;
	default:
		fail("CSR %03x", n);
	}
}

static uint32_t system_(uint32_t op, uint32_t rs1)
{
	const unsigned n = op >> 20, f3 = op >> 12 & 7;
	const uint32_t v = f3 & 4 ? op >> 15 & 31 : rs1;
	uint32_t old;

	if (n == 0x345) { /* mnxti */
		const unsigned i = irq_next(chip.mcause >> 16 & 0xFF);

		if (f3 != 7) {
			fail("mnxti is used in another way");
		}
		chip.mstatus &= ~v;
		if (i) {
			chip.mil = irq_level(i);
			chip.mcause = (chip.mcause & ~0xFFFu) | i;
		}
		return i * 4;
	}
	old = *csr(n);
	if ((f3 & 3) == 1) {
		*csr(n) = v;
	} else if (v) {
		*csr(n) = (f3 & 3) == 2 ? old | v : old & ~v;
	}
	chip.mstatus |= 0x1800;
	if (chip.mstatus & 8) {
		chip.next_event = 0;
	}
	return old;
}

static uint32_t compute(unsigned f3, unsigned f7, uint32_t a, uint32_t b)
{
	if (f7 == 1) {
		cycles += f3 < 4 ? 1 : 16;
		switch (f3) {
		case 0:
			return a * b;
		case 1:
			return (uint32_t)((uint64_t)((int64_t)(int32_t)a * (int32_t)b) >> 32);
		case 2:
			return (uint32_t)((uint64_t)((int64_t)(int32_t)a * (int64_t)b) >> 32);
		case 3:
			return (uint32_t)((uint64_t)a * b >> 32);
		case 4:
			return !b ? UINT32_MAX : a == 0x80000000 && b == UINT32_MAX ? a : (uint32_t)((int32_t)a / (int32_t)b);
		case 5:
			return b ? a / b : UINT32_MAX;
		case 6:
			return !b ? a : a == 0x80000000 && b == UINT32_MAX ? 0 : (uint32_t)((int32_t)a % (int32_t)b);
		default:
			return b ? a % b : a;
		}
	}
	switch (f3) {
	case 0:
		return f7 & 0x20 ? a - b : a + b;
	case 1:
		return a << (b & 31);
	case 2:
		return (int32_t)a < (int32_t)b;
	case 3:
		return a < b;
	case 4:
		return a ^ b;
	case 5:
		return f7 & 0x20 ? (uint32_t)((int32_t)a >> (b & 31)) : a >> (b & 31);
	case 6:
		return a | b;
	default:
		return a & b;
	}
}

static uint32_t atomic(uint32_t op, uint32_t at, uint32_t v)
{
	const unsigned f5 = op >> 27;
	const uint32_t old = f5 == 3 ? 0 : load(at, 4);

	switch (f5) {
	case 2:
		chip.reserved_at = at;
		return old;
	case 3:
		if (chip.reserved_at != at) {
			return 1;
		}
		chip.reserved_at = 1;
		store(at, 4, v);
		return 0;
	case 0:
		v += old;
		break;
	case 1:
		break;
	case 4:
		v ^= old;
		break;
	case 8:
		v |= old;
		break;
	case 12:
		v &= old;
		break;
	case 16:
		v = (int32_t)old < (int32_t)v ? old : v;
		break;
	case 20:
		v = (int32_t)old > (int32_t)v ? old : v;
		break;
	case 24:
		v = old < v ? old : v;
		break;
	default:
		v = old > v ? old : v;
		break;
	}
	store(at, 4, v);
	return old;
}

static void step(void)
{
	/* When it starts, it sees the flash at 0. */
	const uint32_t pc = chip.pc, rom_at = pc < ROM_SIZE ? pc : pc - ROM_AT;
	uint32_t *slot = rom_at < ROM_SIZE ? &chip.op[rom_at / 2] : NULL;
	uint32_t op, next = pc + 4, result;

	if (!slot || pc & 1) {
		fail("runs at %08x", pc);
	}
	if (chip.in_boot && rom_at >= BOOT_SIZE) {
		chip.in_boot = false;
		if (chip.mstatus & 8 || chip.rcu[1] & 3 || chip.rcu[6] || chip.rcu[7] || chip.fmc.keys) {
			fail("the bootloader does not leave the chip as after a reset");
		}
		for (unsigned i = 0; i < 32; i++) { /* the firmware must not count on what is there */
			chip.x[i] = i && i != 2 ? rnd(UINT32_MAX) : 0;
		}
	}
	op = *slot;
	if (!op) {
		memcpy(&op, chip.rom + rom_at, 4);
		if ((op & 3) != 3) {
			const uint32_t c = op & 0xFFFF;

			op = longer(c);
			if (!op) {
				fail("instruction %04x", c);
			}
			op &= ~3u; /* the mark of a short one */
		}
		*slot = op;
	}
	if (!(op & 3)) {
		next = pc + 2;
	}
	const unsigned rd = op >> 7 & 31, f3 = op >> 12 & 7;
	const uint32_t a = chip.x[op >> 15 & 31], b = chip.x[op >> 20 & 31];
	const int32_t imm = (int32_t)op >> 20;

	cycles++;
	chip.instructions++;
	switch (op >> 2 & 31) {
	case 0x00: /* load */
		cycles++;
		result = load(a + (uint32_t)imm, 1u << (f3 & 3));
		result = f3 == 0 ? (uint32_t)(int8_t)result : f3 == 1 ? (uint32_t)(int16_t)result : result;
		break;
	case 0x04:
		result = compute(f3, f3 == 5 ? op >> 25 : 0, a, (uint32_t)imm);
		break;
	case 0x05:
		result = pc + (op & 0xFFFFF000);
		break;
	case 0x08:
		store(a + ((uint32_t)(imm & ~31) | rd), 1u << f3, b);
		goto done;
	case 0x0B:
		cycles += 2;
		result = atomic(op, a, b);
		break;
	case 0x0C:
		result = compute(f3, op >> 25, a, b);
		break;
	case 0x0D:
		result = op & 0xFFFFF000;
		break;
	case 0x18: {
		const uint32_t to = pc + (uint32_t)sign(bits(op, 31, 31) << 12 | bits(op, 7, 7) << 11 | bits(op, 30, 25) << 5 |
								bits(op, 11, 8) << 1, 12);
		const bool less = f3 & 2 ? a < b : (int32_t)a < (int32_t)b;

		if ((f3 & 4 ? less : a == b) != (f3 & 1)) {
			next = to;
			cycles += 2;
		}
		goto done;
	}
	case 0x19:
		result = next;
		next = (a + (uint32_t)imm) & ~1u;
		cycles += 2;
		break;
	case 0x1B:
		result = next;
		next = pc + (uint32_t)sign(bits(op, 31, 31) << 20 | bits(op, 19, 12) << 12 | bits(op, 20, 20) << 11 |
						   bits(op, 30, 21) << 1, 20);
		cycles += 2;
		break;
	case 0x03: /* fence */
		goto done;
	case 0x1C:
		if (f3) {
			result = system_(op | 3, a);
			break;
		}
		if ((op | 3) == 0x30200073) { /* mret */
			next = chip.mepc;
			chip.mstatus = (chip.mstatus & ~8u) | (chip.mstatus >> 4 & 8) | 0x80;
			if (chip.mcause >> 31) {
				chip.mil = chip.mcause >> 16 & 0xFF;
			}
			chip.next_event = 0;
			cycles += 4;
			goto done;
		}
		if ((op | 3) == 0x10500073) { /* wfi */
			chip.sleeps = true;
			chip.next_event = 0;
			goto done;
		}
		if ((op | 3) == 0x73 && chip.x[5] == 2) { /* ecall: Zephyr changes to another task */
			chip.mepc = pc;
			chip.mcause = 0x30000000u | (chip.mstatus & 8) << 24 | chip.mil << 16 | 11;
			chip.mstatus = (chip.mstatus & ~0x88u) | (chip.mstatus & 8) << 4;
			next = chip.mtvec & ~63u;
			goto done;
		}
		fail((op | 3) == 0x73 ? "Zephyr has met an error (a0 is %u)" : "ebreak (a0 is %u)", chip.x[10]);
	default:
		fail("instruction %08x", op);
	}
	if (rd == 2) {
		static bool half; /* an address is put together in two steps */

		if ((op >> 2 & 31) != 5 && !half) {
			stack_moves(chip.x[2], result, !(op >> 2 & 31)); /* loaded: it is another stack */
		}
		half = (op >> 2 & 31) == 5;
	}
	if (rd) {
		chip.x[rd] = result;
	}
done:
	chip.pc = next;
}

static void run_until(uint64_t end)
{
	while (cycles < end) {
		if (cycles < chip.fmc.busy_until) { /* the next instruction has to come from there */
			const uint64_t to = chip.fmc.busy_until < end ? chip.fmc.busy_until : end;

			cycles = to < chip.next_event || chip.next_event <= cycles ? to : chip.next_event;
			if (cycles >= chip.next_event) {
				events();
			}
			continue;
		}
		if (cycles >= chip.next_event) {
			events();
			if (chip.sleeps) {
				const uint64_t to = chip.next_event > cycles ? chip.next_event : cycles + 1;

				chip.slept += to - cycles;
				chip.slept_slowly += chip.slow ? to - cycles : 0;
				cycles = to;
				continue;
			}
		}
		const uint64_t before = cycles;

		step();
		if (chip.slow) {
			cycles += (cycles - before) * 25 / 2;
		}
	}
}

/* --------------------------------- starting ------------------------------- */

/* The button, the watchdog, or after the power was away. */
static void reset(void)
{
	memset(&chip.sound, 0, sizeof(chip.sound));
	uint8_t ram[RAM_SIZE];

	memcpy(ram, chip.ram, sizeof(ram));
	memset(chip.x, 0, sizeof(chip.x));
	chip.pc = 0;
	chip.in_boot = true;
	chip.fmc.ctl = chip.fmc.keys = chip.fmc.option_keys = 0;
	options_load();
	chip.mstatus = 0x1800;
	chip.mcause = chip.mil = chip.mth = chip.cfg = 0;
	chip.mtimecmp = UINT64_MAX;
	chip.mtime = mtime();
	chip.mtime_at = cycles;
	chip.slow = false;
	chip.pll_at = 0;
	memset(chip.irq, 0, sizeof(chip.irq));
	memset(chip.rcu, 0, sizeof(chip.rcu));
	chip.rcu[0] = 0x83;
	chip.rcu[5] = 0x14;
	memset(chip.spi, 0, sizeof(chip.spi));
	memset(&chip.dog, 0, sizeof(chip.dog));
	memset(&chip.adc, 0, sizeof(chip.adc));
	chip.dog.rld_new = 0xFFF;
	for (unsigned i = 0; i < 5; i++) {
		memset(chip.gpio[i], 0, sizeof(chip.gpio[i]));
		chip.gpio[i][0] = chip.gpio[i][1] = 0x44444444;
	}
	for (unsigned i = 0; i < 2; i++) {
		chip.uart[i].ctl0 = 0;
		chip.uart[i].has = chip.uart[i].overrun = false;
		chip.uart[i].sent_at = 0;
	}
	chip.sleeps = false;
	chip.next_event = 0;
	flash.n = sram.n = 0;
	board_pins();
}

static void power_up(void)
{
	flash_loses_power();
	if (cycles < chip.fmc.busy_until) { /* what it was doing is half done */
		for (uint32_t i = 0; i < chip.fmc.size; i++) {
			const uint8_t mask = (uint8_t)rnd(256);
			uint8_t *p = &chip.fmc.changing[i];

			*p = (uint8_t)((*p & mask) | (chip.fmc.before[i] & ~mask));
		}
	}
	chip.fmc.busy_until = 0;
	for (unsigned i = 0; i < RAM_SIZE; i++) {
		chip.ram[i] = (uint8_t)rnd(256);
	}
	for (unsigned i = 0; i < sizeof(sram.data); i++) {
		sram.data[i] = (uint8_t)rnd(256);
	}
	sd_power_up();
	reset();
}

static uint32_t get_le(const uint8_t *p, unsigned bytes)
{
	uint32_t v = 0;

	while (bytes--) {
		v = v << 8 | p[bytes];
	}
	return v;
}

static uint32_t read_file(const char *directory, const char *name, uint8_t *to, uint32_t most)
{
	char path[400];
	FILE *f;
	size_t size;

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	f = fopen(path, "rb");
	size = f ? fread(to, 1, most, f) : 0;
	if (!size) {
		fprintf(stderr, "%s cannot be read\n", path);
		exit(2);
	}
	fclose(f);
	return (uint32_t)size;
}

/* Finds out from a program's elf file where its stacks are. */
static void find_stacks(const char *directory, const char *name)
{
	static uint8_t elf[8 << 20];

	if (read_file(directory, name, elf, sizeof(elf)) < 52 || memcmp(elf, "\x7F""ELF\1\1", 6) || get_le(elf + 18, 2) != 243) {
		fprintf(stderr, "%s is no firmware\n", name);
		exit(2);
	}
	for (unsigned i = 0; i < get_le(elf + 48, 2); i++) {
		const uint8_t *section = elf + get_le(elf + 32, 4) + i * 40;

		if (get_le(section + 4, 4) != 2) {
			continue;
		}
		const char *names = (const char *)elf + get_le(elf + get_le(elf + 32, 4) + get_le(section + 24, 4) * 40 + 16, 4);

		for (uint32_t k = 0; k < get_le(section + 20, 4); k += 16) {
			const uint8_t *symbol = elf + get_le(section + 16, 4) + k;
			const char *is = names + get_le(symbol, 4);

			for (unsigned n = 0; n < 4; n++) {
				if (!strcmp(is, stack[n].name)) {
					stack[n].base = get_le(symbol + 4, 4);
					stack[n].size = get_le(symbol + 8, 4);
					stack[n].lowest = stack[n].base + stack[n].size;
				}
			}
			if (!strcmp(is, "boot_stack")) {
				stack[4].base = get_le(symbol + 4, 4);
				stack[4].size = RAM_AT + RAM_SIZE - stack[4].base;
				stack[4].lowest = RAM_AT + RAM_SIZE;
			}
		}
	}
}

/* What build.sh has made: the chip's whole flash. */
static void load_firmware(const char *directory)
{
	memset(chip.rom, 0xFF, sizeof(chip.rom));
	memset(chip.op, 0, sizeof(chip.op));
	read_file(directory, "terminal.bin", chip.rom, sizeof(chip.rom));
	find_stacks(directory, "build_terminal/zephyr/zephyr.elf");
	find_stacks(directory, "build_bootloader/bootloader.elf");
}

#endif
