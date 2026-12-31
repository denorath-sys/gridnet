/* SPDX-License-Identifier: GPL-3.0-only */
/* Espressif's QEMU has no radio. For ../emulator, what goes to it leaves through UART1 instead, to
 * a program on the PC that plays the air. The modem's UART is the other one there, and only its
 * pins are told of here. SLIP frames, which begin with a letter for what they
 * are.
 *
 * For ../emulator/bluetooth.sh that UART belongs to NimBLE, and there is no other radio. */
#include <string.h>

#include "driver/uart.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "air.h"

#define AIR UART_NUM_1
#ifdef CONFIG_BT_NIMBLE_ENABLED
#define NO_AIR true
#else
#define NO_AIR false
#endif

enum { END = 0xC0, ESCAPE = 0xDB, ESCAPED_END = 0xDC, ESCAPED_ESCAPE = 0xDD };

/* Only one task sends. */
static uint8_t out[2 * (AIR_FRAME_MAX + 8)];
static size_t out_len;

static void put(const uint8_t *data, size_t len)
{
	while (len--) {
		if (*data == END || *data == ESCAPE) {
			out[out_len++] = ESCAPE;
			out[out_len++] = *data == END ? ESCAPED_END : ESCAPED_ESCAPE;
		} else {
			out[out_len++] = *data;
		}
		data++;
	}
}

static void frame(char what, const void *a, size_t a_len, const void *b, size_t b_len)
{
	if (NO_AIR) {
		return;
	}
	out_len = 0;
	put((const uint8_t *)&what, 1);
	put(a, a_len);
	put(b, b_len);
	out[out_len++] = END;
	uart_write_bytes(AIR, out, out_len);
}

static void tell(char what, const void *a, size_t a_len, const void *b, size_t b_len)
{
	static uint16_t least = UINT16_MAX;
	const uint16_t left = (uint16_t)uxTaskGetStackHighWaterMark(NULL);

	frame(what, a, a_len, b, b_len);
	if (left < least && what != 'a' && what != 't') { /* those are from another task */
		least = left;
		frame('H', &left, sizeof(left), NULL, 0);
	}
}

/* QEMU takes its random numbers from the time in seconds, so two chips that start together would
 * have the same key. The street gives each a number of its own. */
static volatile uint32_t seed;

void air_random(void *ctx, uint8_t *data, size_t len)
{
	static uint32_t x;

	x ^= seed;
	seed = 0;
	esp_fill_random(data, len);
	while (len--) {
		x = x * 1664525 + 1013904223;
		*data++ ^= (uint8_t)(x >> 24);
	}
}

static volatile bool mains;

bool air_mains(bool pin) { return mains; }

static void got(const uint8_t *f, size_t len)
{
	switch (f[0]) {
	case 'm':
		post(MESH_FRAME, NULL, (int8_t)f[1], f + 2, len - 2, true);
		break;
	case 's':
		post(MESH_SENT, NULL, 0, NULL, 0, true);
		break;
	case 'l':
		post(LINK_FRAME, f + 1, 0, f + 7, len - 7, true);
		break;
	case 'f':
		post(NETWORK_FOUND, NULL, (int8_t)f[1], f + 2, len - 2, true);
		break;
	case 'e':
		post(SCAN_DONE, NULL, 0, NULL, 0, true);
		break;
	case 'j':
		post(LINK_JOINED, NULL, 0, NULL, 0, true);
		break;
	case 'r':
		memcpy((void *)&seed, f + 1, sizeof(seed));
		break;
	case 'v':
		mains = f[1];
		break;
	case 'x':
		post(LINK_LOST, NULL, 0, NULL, 0, true);
		break;
	default:
		break;
	}
}

static void listen_to_air(void *arg)
{
	static uint8_t frame[AIR_FRAME_MAX + 8];
	size_t len = 0;
	bool escaped = false;
	uint8_t c;

	for (;;) {
		if (uart_read_bytes(AIR, &c, 1, portMAX_DELAY) != 1) {
			continue;
		}
		if (c == END) {
			if (len) {
				got(frame, len);
			}
			len = 0;
			escaped = false;
		} else if (c == ESCAPE) {
			escaped = true;
		} else if (len < sizeof(frame)) {
			frame[len++] = !escaped ? c : c == ESCAPED_END ? END : ESCAPE;
			escaped = false;
		}
	}
}

void air_begin(bool adapter)
{
	const uart_config_t cfg = {.baud_rate = 921600, .data_bits = UART_DATA_8_BITS, .stop_bits = UART_STOP_BITS_1};

	if (NO_AIR) {
		return;
	}
	ESP_ERROR_CHECK(uart_driver_install(AIR, 4096, 4096, 0, NULL, ESP_INTR_FLAG_IRAM));
	ESP_ERROR_CHECK(uart_param_config(AIR, &cfg));
	xTaskCreate(listen_to_air, "air", 3072, NULL, 13, NULL);
	tell(adapter ? 'a' : 't', NULL, 0, NULL, 0);
	while (!seed) {
		vTaskDelay(1);
	}
}

void air_mesh_send(void *ctx, const uint8_t *data, size_t len)
{
	tell('M', data, len, NULL, 0);
	if (NO_AIR) {
		post(MESH_SENT, NULL, 0, NULL, 0, false);
	}
}
void air_link_send(void *ctx, const uint8_t *mac, const uint8_t *data, size_t len)
{
	static const uint8_t to_adapter[6];

	tell('L', mac ? mac : to_adapter, 6, data, len);
}
void air_scan(void *ctx)
{
	tell('S', NULL, 0, NULL, 0);
	if (NO_AIR) {
		post(SCAN_DONE, NULL, 0, NULL, 0, false);
	}
}
void air_join(void *ctx, const char *name, const char *passphrase)
{
	tell('J', name, strlen(name) + 1, passphrase, strlen(passphrase));
}
void air_leave(void *ctx) { tell('Q', NULL, 0, NULL, 0); }
void air_serve(void *ctx, const char *name, const char *passphrase)
{
	tell('A', name, strlen(name) + 1, passphrase, strlen(passphrase));
}
void air_listen(void *ctx, bool always)
{
	const uint8_t v = always;

	tell('P', &v, 1, NULL, 0);
}
void air_pin(char which, bool low)
{
	const uint8_t v = low;

	tell(which, &v, 1, NULL, 0);
}
void air_light(void *ctx, bool on)
{
	const uint8_t v = on;

	tell('I', &v, 1, NULL, 0);
}

#ifndef CONFIG_BT_NIMBLE_ENABLED
void keys_begin(void) {}
void keys_seek(void *ctx) {}
void keys_choose(void *ctx, const uint8_t *id) {}
void keys_stop(void *ctx) {}
void keys_forget(void *ctx) {}
#else
/* NimBLE's own in v5.4.2, of which we only use the UART here, waits for its task for ever. */
int __wrap_hal_uart_close(int port)
{
	vTaskDelete(xTaskGetHandle("hci_uart_rx_tas"));
	return uart_driver_delete((uart_port_t)port);
}
#endif
