/* SPDX-License-Identifier: GPL-3.0-only */
/* The Terminal's bootloader: this file has what touches the GD32VF103CBT6 and the Main
 * Board. What it does is in ../src/boot. No interrupts, no RTOS, and no variable that starts
 * with a value: start.S would not set it. */
#include <gd32vf103.h>

#include "../src/boot/boot.h"
#include "../src/display/display.h"

#include "key.h" /* made by ../terminal/build.sh */

#define FIRMWARE 0x08005000u
#define END 0x08020000u
#define OPTIONS ((volatile uint16_t *)0x1FFFF800u)
#define OPTION_COUNT 8
#define OPTION_WP 4 /* the first of the four that protect 4 KB with each bit: 0 protects */
#define OWN_WP ((1u << (FIRMWARE - 0x08000000u) / 4096) - 1)

#define FLASH_CS BIT(0) /* port A */
#define RAM_CS BIT(1)
#define CARD_CS BIT(2)
#define DISPLAY_RESET BIT(1) /* port B */
#define DISPLAY_CS BIT(12)

#define CORE 108000000u

static struct gn_display display;

/* ----------------------------------- time --------------------------------- */

static void wait_ms(void *ctx)
{
	/* The timer runs at a quarter of the core's clock. */
	volatile uint32_t *const now = (volatile uint32_t *)0xD1000000;
	const uint32_t from = *now;

	(void)ctx;
	while (*now - from < CORE / 4 / 1000) {
	}
}

/* ----------------------------------- SPI ---------------------------------- */

/* CTL0 for SPI mode 0 or 3, from the bus's 54 MHz divided by 2, 4, 8 ... 256. */
static void speed(uint32_t spi, uint32_t psc, uint32_t mode)
{
	SPI_CTL0(spi) = SPI_MASTER | SPI_CTL0_SWNSSEN | CTL0_PSC(psc) | mode;
	SPI_CTL0(spi) |= SPI_CTL0_SPIEN;
}

static uint8_t exchange(uint32_t spi, uint8_t out)
{
	SPI_DATA(spi) = out;
	while (!(SPI_STAT(spi) & SPI_STAT_RBNE)) {
	}
	return (uint8_t)SPI_DATA(spi);
}

static void on_card_speed(void *ctx, bool fast)
{
	(void)ctx;
	speed(SPI0, fast ? 1 : 7, 0); /* 13.5 MHz, 211 kHz */
}

static void on_card_select(void *ctx, bool on)
{
	(void)ctx;
	GPIO_BOP(GPIOA) = on ? CARD_CS << 16 : CARD_CS;
}

static uint8_t on_card_exchange(void *ctx, uint8_t out)
{
	(void)ctx;
	return exchange(SPI0, out);
}

/* --------------------------------- display -------------------------------- */

static void display_bytes(uint32_t psc, const uint8_t *out, uint8_t *in, size_t len)
{
	speed(SPI1, psc, SPI_CTL0_CKPL | SPI_CTL0_CKPH);
	GPIO_BOP(GPIOB) = DISPLAY_CS << 16;
	while (len--) {
		const uint8_t byte = exchange(SPI1, *out++);

		if (in) {
			*in++ = byte;
		}
	}
	GPIO_BOP(GPIOB) = DISPLAY_CS;
}

static void on_display_reset(void *ctx, bool active)
{
	(void)ctx;
	GPIO_BOP(GPIOB) = active ? DISPLAY_RESET << 16 : DISPLAY_RESET;
}

static void on_display_wait(void *ctx, unsigned ms)
{
	while (ms--) {
		wait_ms(ctx);
	}
}

static void on_display_write(void *ctx, bool fast, const uint8_t *data, size_t len)
{
	(void)ctx;
	display_bytes(fast ? 1 : 3, data, NULL, len); /* 13.5 or 3.4 MHz */
}

static uint8_t on_display_read(void *ctx, uint8_t first)
{
	uint8_t data[2] = {first, 0};

	(void)ctx;
	display_bytes(2, data, data, 2); /* 6.75 MHz */
	return data[1];
}

/* It stays dark, and as it is, as long as there is nothing to say. */
static void on_say(void *ctx, unsigned row, const char *text)
{
	static const struct gn_display_host host = {NULL, on_display_reset, on_display_wait, on_display_write,
						    on_display_read};

	(void)ctx;
	if (!display.host.write || !gn_display_ok(&display)) {
		gn_display_init(&display, &host);
		gn_display_light(&display, false, 3);
	}
	gn_display_say(&display, 4 + 2 * row, text);
}

/* ---------------------------------- flash --------------------------------- */

static void flash_ready(void)
{
	while (FMC_STAT & FMC_STAT_BUSY) {
	}
}

static void flash_open(void)
{
	if (FMC_CTL & FMC_CTL_LK) {
		FMC_KEY = UNLOCK_KEY0;
		FMC_KEY = UNLOCK_KEY1;
	}
	flash_ready();
	FMC_STAT = FMC_STAT_PGERR | FMC_STAT_WPERR | FMC_STAT_ENDF; /* writing a 1 clears it */
}

static void on_erase(void *ctx, uint32_t at)
{
	(void)ctx;
	flash_open();
	FMC_CTL |= FMC_CTL_PER;
	FMC_ADDR = FIRMWARE + at;
	FMC_CTL |= FMC_CTL_START;
	flash_ready();
	FMC_CTL &= ~FMC_CTL_PER;
	FMC_CTL |= FMC_CTL_LK;
}

static void on_program(void *ctx, uint32_t at, const uint8_t data[GN_BOOT_PAGE])
{
	(void)ctx;
	flash_open();
	FMC_CTL |= FMC_CTL_PG;
	for (uint32_t i = 0; i < GN_BOOT_PAGE; i += 4) {
		REG32(FIRMWARE + at + i) = (uint32_t)data[i + 3] << 24 | (uint32_t)data[i + 2] << 16 |
					   (uint32_t)data[i + 1] << 8 | data[i];
		flash_ready();
	}
	FMC_CTL &= ~FMC_CTL_PG;
	FMC_CTL |= FMC_CTL_LK;
}

/* As the chip takes them when it starts: with a wrong complement it is 0xFF. */
static uint16_t option(unsigned i)
{
	const uint16_t v = OPTIONS[i];

	return (v & 0xFF) == (~v >> 8 & 0xFF) ? v & 0xFF : 0xFF;
}

static void option_put(unsigned i, uint16_t v)
{
	OPTIONS[i] = v; /* the chip adds the complement */
	flash_ready();
}

/* From the next start on, the chip refuses to erase or write this program, whatever the firmware
 * does by mistake. The option bytes can only be erased all together, and without the first of them
 * the chip locks itself against JTAG. So that one is written first. If the power fails before, all
 * goes on working, but it stays locked: taking that back would make the chip erase everything. */
static void protect(void)
{
	uint16_t v[OPTION_COUNT];

	if (!(option(OPTION_WP) & OWN_WP)) {
		return;
	}
	for (unsigned i = 0; i < OPTION_COUNT; i++) {
		v[i] = option(i);
	}
	v[0] = FMC_OBSTAT & FMC_OBSTAT_SPC ? FMC_USPC : FMC_NSPC;
	v[OPTION_WP] &= (uint16_t)~OWN_WP;

	flash_open();
	FMC_OBKEY = UNLOCK_KEY0;
	FMC_OBKEY = UNLOCK_KEY1;
	while (!(FMC_CTL & FMC_CTL_OBWEN)) {
	}
	FMC_CTL |= FMC_CTL_OBER;
	FMC_CTL |= FMC_CTL_START;
	flash_ready();
	FMC_CTL &= ~FMC_CTL_OBER;
	FMC_CTL |= FMC_CTL_OBPG;
	for (unsigned i = 0; i < OPTION_COUNT; i++) {
		option_put(i, v[i]);
	}
	FMC_CTL &= ~(FMC_CTL_OBPG | FMC_CTL_OBWEN);
	FMC_CTL |= FMC_CTL_LK;
}

/* -------------------------------- everything ------------------------------ */

static void begin(void)
{
	SystemInit(); /* 108 MHz from the crystal */
	RCU_CFG0 |= RCU_APB2_CKAHB_DIV2; /* an SD card has to start slowly */
	RCU_APB2EN |= RCU_APB2EN_PAEN | RCU_APB2EN_PBEN | RCU_APB2EN_SPI0EN;
	RCU_APB1EN |= RCU_APB1EN_SPI1EN;

	/* What they start with, before they become outputs. */
	GPIO_BOP(GPIOA) = FLASH_CS | RAM_CS | CARD_CS;
	GPIO_BOP(GPIOB) = DISPLAY_CS | DISPLAY_RESET << 16;
	/* PA0 to 2: outputs. PA5 and 7, PB13 and 15: SPI. All 50 MHz, all others as they were. */
	GPIO_CTL0(GPIOA) = 0xB4B44333;
	GPIO_CTL0(GPIOB) = 0x44444434;
	GPIO_CTL1(GPIOB) = 0xB4B34444;
}

/* The firmware finds everything as after a reset. */
static void end(void)
{
	while (SPI_STAT(SPI0) & SPI_STAT_TRANS) {
	}
	RCU_APB2RST = RCU_APB2RST_PARST | RCU_APB2RST_PBRST | RCU_APB2RST_SPI0RST;
	RCU_APB1RST = RCU_APB1RST_SPI1RST;
	RCU_APB2RST = 0;
	RCU_APB1RST = 0;
	RCU_APB2EN = 0;
	RCU_APB1EN = 0;
	RCU_CFG0 &= ~RCU_CFG0_SCS; /* its own 8 MHz */
	while (RCU_CFG0 & RCU_CFG0_SCSS) {
	}
}

uint32_t boot(void)
{
	static const struct gn_boot_host host = {
		.card = {NULL, on_card_speed, on_card_select, on_card_exchange, wait_ms},
		.key = key,
		.flash = (const uint8_t *)FIRMWARE,
		.room = END - FIRMWARE,
		.address = FIRMWARE,
		.erase = on_erase,
		.program = on_program,
		.say = on_say,
	};
	uint32_t start;

	begin();
	protect();
	start = gn_boot(&host);
	end();
	return start;
}
