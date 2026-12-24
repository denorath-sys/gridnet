/* SPDX-License-Identifier: GPL-3.0-only */
/* A program for the first start of an Adapter's board, in place of main.c: docs/bring-up.md.
 *
 * It has no radio and no keys, and stores nothing. It says once a second on the programming header
 * (115200 baud) how the modem is, and sends only when it is told to: `s` starts, `q` stops. It
 * sends with the same driver as always, so with the level that is to be measured. */
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../../src/plc/plc.h"

#define PC UART_NUM_0
#define MODEM UART_NUM_1
#define MAINS_OK GPIO_NUM_3 /* high while the mains supply works */
#define MODEM_TXD GPIO_NUM_4
#define MODEM_RXD GPIO_NUM_5
#define MODEM_RESETN GPIO_NUM_6
#define MODEM_T_REQ GPIO_NUM_7
#define LIGHT GPIO_NUM_8 /* on when low */

static struct gn_plc plc;
static bool sending;
static uint32_t count, good, broken;
static int64_t light_until;

static void say(const char *format, ...)
{
	char line[200];
	va_list args;

	va_start(args, format);
	const int len = vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	uart_write_bytes(PC, line, len < (int)sizeof(line) ? len : (int)sizeof(line) - 1);
}

/* What a packet of ours looks like: its number, and bytes that follow from it. */
static uint8_t pattern(uint32_t number, size_t i)
{
	return i < 4 ? (uint8_t)(number >> 8 * i) : (uint8_t)((number + i) * 167);
}

static void on_reset(void *ctx, bool on)
{
	gpio_set_level(MODEM_RESETN, !on);
}

static void on_request(void *ctx, bool on)
{
	gpio_set_level(MODEM_T_REQ, !on);
}

static void on_write(void *ctx, const uint8_t *data, size_t len, bool command)
{
	if (command) {
		uart_write_bytes(MODEM, data, 1);
		uart_wait_tx_done(MODEM, pdMS_TO_TICKS(20));
		on_request(ctx, false);
		data++;
		len--;
	}
	uart_write_bytes(MODEM, data, len);
}

static size_t on_take(void *ctx, uint8_t out[GN_PLC_MAX])
{
	if (!sending) {
		return 0;
	}
	for (size_t i = 0; i < GN_PLC_MAX; i++) {
		out[i] = pattern(count, i);
	}
	return GN_PLC_MAX;
}

static void on_done(void *ctx, bool finished)
{
	count += finished;
}

static void on_heard(void *ctx, const uint8_t *data, size_t len)
{
	uint32_t number = 0;
	bool same = len == GN_PLC_MAX;

	for (size_t i = 0; i < 4 && i < len; i++) {
		number |= (uint32_t)data[i] << 8 * i;
	}
	for (size_t i = 4; same && i < len; i++) {
		same = data[i] == pattern(number, i);
	}
	good += same;
	broken += !same;
	light_until = esp_timer_get_time() / 1000 + 100;
}

static uint32_t on_random(void *ctx, uint32_t max)
{
	return max ? esp_random() % max : 0;
}

static void begin_uart(uart_port_t port, int baud, int tx, int rx)
{
	const uart_config_t cfg = {
		.baud_rate = baud,
		.data_bits = UART_DATA_8_BITS,
		.parity = UART_PARITY_DISABLE,
		.stop_bits = UART_STOP_BITS_1,
		.flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
		.source_clk = UART_SCLK_XTAL,
	};

	ESP_ERROR_CHECK(uart_driver_install(port, 1024, 2048, 0, NULL, 0));
	ESP_ERROR_CHECK(uart_param_config(port, &cfg));
	ESP_ERROR_CHECK(uart_set_pin(port, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
}

static void report(void)
{
	static const char *const states[] = {"held in reset", "starting", "being configured", "ready"};
	static const char *const heat[] = {"below 70", "70 to 100", "100 to 125", "TOO HOT, above 125"};

	say("modem %s, resets %lu | mains %s | %s, sent %lu, refused %lu, line busy %lu, overcurrent %lu | "
	    "heard %lu good %lu broken, SNR %d dB | chip %s C\r\n",
	    states[plc.state], (unsigned long)plc.resets, gpio_get_level(MAINS_OK) ? "yes" : "no",
	    sending ? "SENDING" : "quiet", (unsigned long)plc.sent, (unsigned long)plc.refused, (unsigned long)plc.busy,
	    (unsigned long)plc.overcurrents, (unsigned long)good, (unsigned long)broken, plc.snr, heat[plc.temperature & 3]);
}

void app_main(void)
{
	const struct gn_plc_host host = {NULL, on_reset, on_request, on_write, on_take, on_done, on_heard, on_random};
	const gpio_config_t out = {.pin_bit_mask = 1ull << MODEM_RESETN | 1ull << MODEM_T_REQ, .mode = GPIO_MODE_OUTPUT};
	const gpio_config_t in = {.pin_bit_mask = 1ull << MAINS_OK, .mode = GPIO_MODE_INPUT};
	int64_t report_at = 0;
	uint8_t data[64];
	int len;

	gpio_set_level(MODEM_RESETN, 0);
	gpio_set_level(MODEM_T_REQ, 1);
	gpio_set_level(LIGHT, 1);
	ESP_ERROR_CHECK(gpio_config(&out));
	ESP_ERROR_CHECK(gpio_config(&in));
	ESP_ERROR_CHECK(gpio_set_direction(LIGHT, GPIO_MODE_OUTPUT_OD));
	begin_uart(PC, 115200, GPIO_NUM_21, GPIO_NUM_20);
	begin_uart(MODEM, 57600, MODEM_RXD, MODEM_TXD);
	say("\r\nGRIDNET Adapter, bench program. s: send, q: be quiet. %d Hz, gain %d\r\n", GN_PLC_FREQUENCY, GN_PLC_GAIN);
	gn_plc_init(&plc, &host, esp_timer_get_time() / 1000);
	for (;;) {
		const int64_t now = esp_timer_get_time() / 1000;

		while ((len = uart_read_bytes(MODEM, data, sizeof(data), 0)) > 0) {
			gn_plc_bytes(&plc, data, (size_t)len, now);
		}
		gn_plc_run(&plc, sending, now);
		while (uart_read_bytes(PC, data, 1, 0) > 0) {
			sending = data[0] == 's' ? true : data[0] == 'q' ? false : sending;
		}
		gpio_set_level(LIGHT, now >= light_until);
		if (now >= report_at) {
			report_at = now + 1000;
			report();
		}
		vTaskDelay(1);
	}
}
