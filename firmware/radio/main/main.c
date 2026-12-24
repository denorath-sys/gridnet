/* SPDX-License-Identifier: GPL-3.0-only */
/* The program of the ESP32-C3, in a Terminal or an Adapter. What it does is in
 * ../../src/unit; here is what touches the chip, but for the radio (air.h).
 *
 * One task does everything, and owns the struct gn_unit. Wi-Fi and the UART have tasks of their
 * own, which put what happens into a queue. */
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include <string.h>

#include "../../src/unit/unit.h"
#include "air.h"

#ifdef CONFIG_GRIDNET_ADAPTER
#define ROLE GN_ADAPTER
#else
#define ROLE GN_TERMINAL
#endif

#define CONSOLE UART_NUM_0
#define LIGHT GPIO_NUM_8 /* the Adapter's, on when low */
#define STACK 10240
#define LONGEST_WAIT 3000 /* ms: the watchdog wants to hear from us */

static QueueHandle_t events, uart_events;
static const esp_partition_t *partition;
static struct gn_unit unit;

static int64_t now(void)
{
	return esp_timer_get_time() / 1000;
}

bool post(uint8_t what, const uint8_t *mac, int8_t strength, const void *data, size_t len, bool wait)
{
	struct event e = {.what = what, .strength = strength};

	if (len > sizeof(e.data)) {
		return false;
	}
	if (mac) {
		memcpy(e.mac, mac, sizeof(e.mac));
	}
	if (len) {
		memcpy(e.data, data, len);
	}
	e.len = (uint8_t)len;
	return xQueueSend(events, &e, wait ? portMAX_DELAY : 0) == pdTRUE;
}

/* ---------------------------------- flash --------------------------------- */

static bool on_read(void *ctx, uint32_t addr, void *data, size_t len)
{
	return esp_partition_read(partition, addr, data, len) == ESP_OK;
}

static bool on_erase(void *ctx, uint32_t sector)
{
	return esp_partition_erase_range(partition, sector * GN_SECTOR_SIZE, GN_SECTOR_SIZE) == ESP_OK;
}

static bool on_program(void *ctx, uint32_t addr, const void *data, size_t len)
{
	return esp_partition_write(partition, addr, data, len) == ESP_OK;
}

/* ---------------------------------- others -------------------------------- */

static void on_random(void *ctx, uint8_t *out, size_t len)
{
	esp_fill_random(out, len); /* real randomness, because the radio is on */
}

static void on_write(void *ctx, const uint8_t *data, size_t len)
{
	uart_write_bytes(CONSOLE, data, len);
}

static void on_restart(void *ctx)
{
	uart_wait_tx_done(CONSOLE, pdMS_TO_TICKS(100));
	esp_restart();
}

static void listen_to_uart(void *arg)
{
	static uint8_t data[AIR_FRAME_MAX];
	uart_event_t e;

	for (;;) {
		if (xQueueReceive(uart_events, &e, portMAX_DELAY) != pdTRUE) {
			continue;
		}
		if (e.type == UART_FIFO_OVF || e.type == UART_BUFFER_FULL) {
			uart_flush_input(CONSOLE); /* the main processor asks again */
			xQueueReset(uart_events);
			continue;
		}
		for (;;) {
			const int len = uart_read_bytes(CONSOLE, data, sizeof(data), 0);

			if (len <= 0) {
				break;
			}
			post(BYTES, NULL, 0, data, (size_t)len, true);
		}
	}
}

static void begin_uart(void)
{
	const uart_config_t cfg = {
		.baud_rate = 115200,
		.data_bits = UART_DATA_8_BITS,
		.parity = UART_PARITY_DISABLE,
		.stop_bits = UART_STOP_BITS_1,
		.flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
		.source_clk = UART_SCLK_XTAL,
	};

	/* With room for what is said to the main processor, so that nobody waits for it. */
	ESP_ERROR_CHECK(uart_driver_install(CONSOLE, 1024, 2048, 16, &uart_events, ESP_INTR_FLAG_IRAM));
	ESP_ERROR_CHECK(uart_param_config(CONSOLE, &cfg));
	ESP_ERROR_CHECK(uart_set_pin(CONSOLE, GPIO_NUM_21, GPIO_NUM_20, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
	ESP_ERROR_CHECK(xTaskCreate(listen_to_uart, "uart", 3072, NULL, 12, NULL) == pdPASS ? ESP_OK : ESP_FAIL);
}

static void on_light(void *ctx, bool on)
{
	gpio_set_level(LIGHT, !on);
	air_light(ctx, on);
}

static void begin_light(void)
{
	gpio_set_level(LIGHT, 1);
	ESP_ERROR_CHECK(gpio_set_direction(LIGHT, GPIO_MODE_OUTPUT_OD));
}

/* ----------------------------------- all ---------------------------------- */

static void happened(const struct event *e)
{
	switch (e->what) {
	case MESH_FRAME:
		gn_unit_mesh(&unit, e->data, e->len, e->strength, now());
		break;
	case MESH_SENT:
		gn_unit_sent(&unit, now());
		break;
	case LINK_FRAME:
		gn_unit_link(&unit, e->mac, e->data, e->len, now());
		break;
#ifndef CONFIG_GRIDNET_ADAPTER
	case NETWORK_FOUND:
		gn_unit_found(&unit, (const char *)e->data, e->strength);
		break;
	case SCAN_DONE:
		gn_unit_scanned(&unit, now());
		break;
	case LINK_JOINED:
		gn_unit_joined(&unit, now());
		break;
	case LINK_LOST:
		gn_unit_lost(&unit, now());
		break;
	case BYTES:
		gn_unit_bytes(&unit, e->data, e->len, now());
		break;
#endif
	default:
		break;
	}
}

static void everything(void *arg)
{
	static struct event e;
	const struct gn_unit_host host = {
		.flash = {NULL, partition->size / GN_SECTOR_SIZE, on_read, on_erase, on_program},
		.random = on_random,
		.mesh_send = air_mesh_send,
		.link_send = air_link_send,
		.write = on_write,
		.scan = air_scan,
		.join = air_join,
		.leave = air_leave,
		.listen = air_listen,
		.restart = on_restart,
		.serve = air_serve,
		.light = on_light,
	};

	ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
	if (!gn_unit_init(&unit, ROLE, esp_reset_reason() == ESP_RST_POWERON, &host, now())) {
		vTaskDelay(pdMS_TO_TICKS(5000)); /* the flash does not work: perhaps next time */
		esp_restart();
	}
	for (;;) {
		int64_t wait = gn_unit_next(&unit);

		esp_task_wdt_reset();
		wait = wait <= now() ? 0 : wait - now();
		wait = wait > LONGEST_WAIT ? LONGEST_WAIT : wait;
		/* Rounded up, or it would run in circles during the last tick. */
		if (xQueueReceive(events, &e, (TickType_t)((wait + portTICK_PERIOD_MS - 1) / portTICK_PERIOD_MS)) == pdTRUE) {
			happened(&e);
		}
		gn_unit_run(&unit, now());
	}
}

void app_main(void)
{
	partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, "node");
	events = xQueueCreate(32, sizeof(struct event));
	if (!partition || !events) {
		abort();
	}
	if (ROLE == GN_ADAPTER) {
		begin_light();
	}
	/* Only what Espressif's radio driver has measured about this chip. */
	if (nvs_flash_init() != ESP_OK) {
		nvs_flash_erase();
		nvs_flash_init();
	}
	/* Before the first random number. */
	air_begin(ROLE == GN_ADAPTER);
	if (ROLE == GN_TERMINAL) {
		begin_uart();
	}
	if (xTaskCreate(everything, "gridnet", STACK, NULL, 5, NULL) != pdPASS) {
		abort();
	}
}
