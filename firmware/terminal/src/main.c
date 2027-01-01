/* SPDX-License-Identifier: GPL-3.0-only */
/* The Terminal's main processor, a GD32VF103CBT6: this file has what touches the Main
 * Board, and files.c its memory chips. The program itself is in firmware/src. */
#include <gd32vf103.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>

#include "../../src/machine/machine.h"
#include "files.h"
#include "nap.h"
#include "sound.h"
#include "spi.h"

/* Names as in GigaDevice's data sheet; the board's drawing counts SPI from 1. */
#define DISPLAY_RESET BIT(1)
#define KEY_LIGHT BIT(5)
#define CLOCK_SCL BIT(6)
#define CLOCK_SDA BIT(7)
#define RADIO_RESET BIT(8)
#define RADIO_LOADER BIT(9)
#define DISPLAY_CS BIT(12)

static struct gn_machine machine;
static K_SEM_DEFINE(arrived, 0, 1);

static void set(uint32_t pin, bool high)
{
	GPIO_BOP(GPIOB) = high ? pin : pin << 16;
}

/* ---------------------------------- UARTs --------------------------------- */

#define RADIO DEVICE_DT_GET(DT_NODELABEL(usart0))
#define KEYBOARD DEVICE_DT_GET(DT_NODELABEL(usart2))

/* The interrupt moves only `head`, the task only `tail`. */
struct queue {
	volatile uint16_t head, tail;
	uint16_t size; /* a power of 2 */
	uint8_t *data;
};
static uint8_t radio_data[512], keyboard_data[32];
static struct queue radio = {0, 0, sizeof(radio_data), radio_data};
static struct queue keyboard = {0, 0, sizeof(keyboard_data), keyboard_data};

static void on_uart(const struct device *uart, void *to)
{
	struct queue *q = to;
	const uintptr_t status = uart == RADIO ? DT_REG_ADDR(DT_NODELABEL(usart0)) : DT_REG_ADDR(DT_NODELABEL(usart2));
	bool nothing = true;
	uint8_t byte;

	while (uart_fifo_read(uart, &byte, 1) == 1) {
		nothing = false;
		if ((uint16_t)(q->head - q->tail) < q->size) { /* else it is lost, and asked for again */
			q->data[q->head & (q->size - 1)] = byte;
			q->head++;
		}
	}
	/* A byte that was lost leaves a mark, which calls us again and again if it came after the status was read
	 * and before the data. Reading both once more takes it away. Not each time: at 8 MHz there are only 700
	 * cycles until the next byte. Zephyr's uart_err_check() takes the numbers of the bits for masks here and
	 * never sees it. */
	if (nothing && sys_read32(status) & BIT(3)) {
		(void)sys_read32(status + 4);
	}
	k_sem_give(&arrived);
}

static bool take(struct queue *q, uint8_t *byte)
{
	if (q->head == q->tail) {
		return false;
	}
	*byte = q->data[q->tail & (q->size - 1)];
	q->tail++;
	return true;
}

/* The ESP32-C3 sleeps when it has not heard from us for 200 ms (firmware/radio/main/main.c).
 * Whatever wakes it up is lost to it. Zeros mean nothing, and three are enough. */
#define AWAKE 100
#define WAKING 10

static int64_t spoken_at = INT64_MIN / 2;

static bool wake_radio(void)
{
	if (now() - spoken_at < AWAKE) {
		return false;
	}
	for (int i = 0; i < 8; i++) {
		uart_poll_out(RADIO, 0);
	}
	spoken_at = now();
	return true;
}

static void on_to_radio(void *ctx, const uint8_t *data, size_t len)
{
	ARG_UNUSED(ctx);
	if (wake_radio()) {
		k_msleep(WAKING);
	}
	while (len--) {
		uart_poll_out(RADIO, *data++);
	}
	spoken_at = now();
}

/* ------------------------------ single lines ------------------------------ */

static void on_reset_radio(void *ctx, bool active)
{
	ARG_UNUSED(ctx);
	set(RADIO_RESET, !active);
	if (active) {
		k_msleep(12); /* the least it needs is 10, and whoever calls may be late */
	}
}

static void on_key_light(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	set(KEY_LIGHT, on);
}

static void on_ring(void *ctx, unsigned loudness)
{
	ARG_UNUSED(ctx);
	sound_ring(loudness);
}

static void on_clock_wires(void *ctx, bool scl, bool sda)
{
	ARG_UNUSED(ctx);
	set(CLOCK_SDA, sda);
	set(CLOCK_SCL, scl);
	k_busy_wait(3);
}

static bool on_clock_sda(void *ctx)
{
	ARG_UNUSED(ctx);
	return GPIO_ISTAT(GPIOB) & CLOCK_SDA;
}

/* --------------------------------- display -------------------------------- */

/* The RA8875 allows a third of its own clock for writing, a sixth for reading, and that
 * clock is only 20 MHz until it has been set up. */
#define FAST 20000000
#define READING 10000000
#define SLOW 6600000

static void display_bytes(uint32_t hz, const uint8_t *out, uint8_t *in, size_t len)
{
	spi_speed(SPI1, hz, true);
	set(DISPLAY_CS, false);
	spi_bytes(SPI1, out, in, len);
	set(DISPLAY_CS, true);
}

static void on_display_reset(void *ctx, bool active)
{
	ARG_UNUSED(ctx);
	set(DISPLAY_RESET, !active);
}

static void on_display_wait(void *ctx, unsigned ms)
{
	ARG_UNUSED(ctx);
	k_msleep(ms);
}

static void on_display_write(void *ctx, bool fast, const uint8_t *data, size_t len)
{
	ARG_UNUSED(ctx);
	display_bytes(fast ? FAST : SLOW, data, NULL, len);
}

static uint8_t on_display_read(void *ctx, uint8_t first)
{
	uint8_t data[2] = {first, 0};

	ARG_UNUSED(ctx);
	display_bytes(READING, data, data, sizeof(data));
	return data[1];
}

/* ---------------------------------- power --------------------------------- */

#define BATTERY BIT(3)	  /* PA3, channel 3: half of the cell's voltage */
#define CABLE BIT(0)	  /* PB0: half of the cable's voltage */
#define POWER_KEY BIT(11) /* PA11 */
#define POWER_OFF BIT(12) /* PA12: low lets go of the 5 V, which hold themselves otherwise */

static void power_begin(void)
{
	RCU_APB2EN |= RCU_APB2EN_PAEN | RCU_APB2EN_ADC0EN;
	gpio_init(GPIOA, GPIO_MODE_AIN, GPIO_OSPEED_2MHZ, BATTERY | POWER_OFF);
	gpio_init(GPIOA, GPIO_MODE_IN_FLOATING, GPIO_OSPEED_2MHZ, POWER_KEY);
	gpio_init(GPIOB, GPIO_MODE_IN_FLOATING, GPIO_OSPEED_2MHZ, CABLE);
}

static unsigned on_battery(void *ctx)
{
	uint32_t sum = 0;

	ARG_UNUSED(ctx);
	/* It is off in between. Its clock is a quarter of 54 MHz: 14 are allowed. */
	RCU_CFG0 = (RCU_CFG0 & ~(RCU_CFG0_ADCPSC | RCU_CFG0_ADCPSC_2)) | BIT(14);
	ADC_CTL1(ADC0) = ADC_CTL1_ADCON | ADC_CTL1_ETERC | ADC_CTL1_ETSRC; /* starts when told to */
	k_busy_wait(20);
	ADC_CTL1(ADC0) |= ADC_CTL1_RSTCLB;
	while (ADC_CTL1(ADC0) & ADC_CTL1_RSTCLB) {
	}
	ADC_CTL1(ADC0) |= ADC_CTL1_CLB;
	while (ADC_CTL1(ADC0) & ADC_CTL1_CLB) {
	}
	ADC_SAMPT1(ADC0) = 7 << (3 * 3); /* as slowly as it can, for 100k behind 100 nF */
	ADC_RSQ2(ADC0) = 3;
	for (int i = 0; i < 16; i++) {
		ADC_CTL1(ADC0) |= ADC_CTL1_SWRCST;
		while (!(ADC_STAT(ADC0) & ADC_STAT_EOC)) {
		}
		sum += ADC_RDATA(ADC0);
	}
	ADC_CTL1(ADC0) = 0;
	return sum * 6600 / (16 * 4096);
}

static bool on_cable(void *ctx)
{
	ARG_UNUSED(ctx);
	return GPIO_ISTAT(GPIOB) & CABLE;
}

static bool on_button(void *ctx)
{
	ARG_UNUSED(ctx);
	return GPIO_ISTAT(GPIOA) & POWER_KEY;
}

static void on_off(void *ctx)
{
	ARG_UNUSED(ctx);
	GPIO_BC(GPIOA) = POWER_OFF;
	gpio_init(GPIOA, GPIO_MODE_OUT_OD, GPIO_OSPEED_2MHZ, POWER_OFF);
}

/* -------------------------------- watchdog -------------------------------- */

void still_alive(void)
{
	FWDGT_CTL = FWDGT_KEY_RELOAD;
}

/* -------------------------------- everything ------------------------------ */

static void begin(void)
{
	RCU_APB2EN |= RCU_APB2EN_PBEN;
	RCU_APB1EN |= RCU_APB1EN_SPI1EN;

	/* What they start with, before they become outputs. */
	set(DISPLAY_CS | CLOCK_SCL | CLOCK_SDA | RADIO_RESET | RADIO_LOADER, true);
	set(DISPLAY_RESET | KEY_LIGHT, false);
	gpio_init(GPIOB, GPIO_MODE_OUT_PP, GPIO_OSPEED_2MHZ, DISPLAY_RESET | KEY_LIGHT);
	gpio_init(GPIOB, GPIO_MODE_OUT_OD, GPIO_OSPEED_2MHZ, CLOCK_SCL | CLOCK_SDA | RADIO_RESET | RADIO_LOADER);
	gpio_init(GPIOB, GPIO_MODE_OUT_PP, GPIO_OSPEED_50MHZ, DISPLAY_CS);
	gpio_init(GPIOB, GPIO_MODE_AF_PP, GPIO_OSPEED_50MHZ, BIT(13) | BIT(15));

	/* No turn of the loop and no file takes so long; a start with a full archive does.
	 * Its own clock is between 30 and 60 kHz, so it bites after 6 to 13 seconds. */
	FWDGT_CTL = FWDGT_KEY_ENABLE;
	FWDGT_CTL = FWDGT_WRITEACCESS_ENABLE;
	FWDGT_PSC = FWDGT_PSC_DIV256;
	FWDGT_RLD = 1560;
	k_msleep(2); /* until it has seen both; it would bite after 0.3 s */
	still_alive();

	power_begin();
	sound_begin();
	uart_irq_callback_user_data_set(RADIO, on_uart, &radio);
	uart_irq_callback_user_data_set(KEYBOARD, on_uart, &keyboard);
	uart_irq_rx_enable(RADIO);
	uart_irq_rx_enable(KEYBOARD);
}

#define WORTH_IT 5 /* ms */

int main(void)
{
	static const struct gn_machine_host host = {
		.to_radio = on_to_radio,
		.reset_radio = on_reset_radio,
		.key_light = on_key_light,
		.ring = on_ring,
		.mount = files_mount,
		.files = &files,
		.apps = {NULL, files_ram_read, files_ram_write, files_card},
		.display = {NULL, on_display_reset, on_display_wait, on_display_write, on_display_read},
		.clock = {NULL, on_clock_wires, on_clock_sda},
		.power = {NULL, on_battery, on_cable, on_button, on_off},
	};

	begin();
	gn_machine_init(&machine, &host, now());
	for (;;) {
		uint8_t byte;
		int64_t next;

		while (take(&keyboard, &byte)) {
			gn_machine_keyboard(&machine, byte, now());
		}
		while (take(&radio, &byte)) {
			gn_machine_radio(&machine, byte, now());
		}
		next = gn_machine_run(&machine, now());
		still_alive();
		if (machine.power.cable) {
			wake_radio(); /* and it stays awake, or no computer would find it at the cable */
		}
		next -= now();
		if (machine.dark && next >= WORTH_IT && !sound_rings()) {
			nap(&arrived, (unsigned)next);
		} else {
			k_sem_take(&arrived, next > 0 ? K_MSEC(next) : K_NO_WAIT);
		}
	}
}
