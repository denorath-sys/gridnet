/* SPDX-License-Identifier: GPL-3.0-only */
/* The program of the ESP32-C3, in a Terminal or an Adapter. What it does is in
 * ../../src/unit; here is what touches the chip, but for the radio (air.h).
 *
 * One task does everything, and owns the struct gn_unit. Wi-Fi and the UART have tasks of their
 * own, which put what happens into a queue. */
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_partition.h"
#include "esp_pm.h"
#include "esp_sleep.h"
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
#ifdef CONFIG_GRIDNET_EMULATED
#define MODEM UART_NUM_0
#else
#define MODEM UART_NUM_1
#endif
/* As they are called on the board, where ours is the modem's TXD and RXD (hardware/pcb/plc-board). */
#define MODEM_TXD GPIO_NUM_4
#define MODEM_RXD GPIO_NUM_5
#define MODEM_RESETN GPIO_NUM_6
#define MODEM_T_REQ GPIO_NUM_7
#define MAINS_OK GPIO_NUM_3 /* high while the mains supply works */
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

/* ---------------------------------- sleep --------------------------------- */

/* A UART cannot hear while the chip sleeps, nor finish what it was saying. So after every byte the
 * Terminal's stays awake for as long as the main processor counts on (AWAKE in
 * firmware/terminal/src/main.c), and more. It sends some zeros first if it has been longer. */
#ifdef CONFIG_PM_ENABLE
#define STAY_AWAKE 200000 /* us */

static esp_pm_lock_handle_t awake;
static esp_timer_handle_t awake_timer;
static portMUX_TYPE awake_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t awake_until;
static bool is_awake;

/* Called by two tasks. */
static void stay_awake(void)
{
	if (!awake_timer) {
		return; /* it does not sleep yet */
	}
	esp_timer_stop(awake_timer);
	portENTER_CRITICAL(&awake_mux);
	awake_until = esp_timer_get_time() + STAY_AWAKE;
	if (!is_awake) {
		is_awake = true;
		esp_pm_lock_acquire(awake);
	}
	portEXIT_CRITICAL(&awake_mux);
	esp_timer_start_once(awake_timer, STAY_AWAKE); /* or the other one has just done it */
}

static void may_sleep(void *arg)
{
	int64_t left;

	portENTER_CRITICAL(&awake_mux);
	left = awake_until - esp_timer_get_time();
	if (left <= 0 && is_awake) {
		is_awake = false;
		esp_pm_lock_release(awake);
	}
	portEXIT_CRITICAL(&awake_mux);
	if (left > 0) {
		esp_timer_start_once(awake_timer, (uint64_t)left);
	}
}

static void begin_sleep(void)
{
	const esp_timer_create_args_t timer = {.callback = may_sleep, .name = "awake"};
	const esp_pm_config_t cfg = {.max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, .min_freq_mhz = 40, .light_sleep_enable = true};

	ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "uart", &awake));
	ESP_ERROR_CHECK(esp_timer_create(&timer, &awake_timer));
	stay_awake();
	/* Three rising edges on the line wake it up: three zeros. */
	ESP_ERROR_CHECK(uart_set_wakeup_threshold(CONSOLE, 3));
	ESP_ERROR_CHECK(esp_sleep_enable_uart_wakeup(CONSOLE));
	/* Otherwise pins float while it sleeps, and the main processor would hear noise. */
	ESP_ERROR_CHECK(gpio_sleep_sel_dis(GPIO_NUM_20));
	ESP_ERROR_CHECK(gpio_sleep_sel_dis(GPIO_NUM_21));
	ESP_ERROR_CHECK(esp_pm_configure(&cfg));
}
#else
static void stay_awake(void)
{
}

static void begin_sleep(void)
{
}
#endif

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

static void on_write(void *ctx, const uint8_t *data, size_t len)
{
	stay_awake();
	uart_write_bytes(CONSOLE, data, len);
}

static void on_restart(void *ctx)
{
	uart_wait_tx_done(CONSOLE, pdMS_TO_TICKS(100));
	esp_restart();
}

/* Whoever is at the other end asks or sends again if something is lost. */
static void listen_to_uart(void *arg)
{
	const uart_port_t port = ROLE == GN_ADAPTER ? MODEM : CONSOLE;
	static uint8_t data[AIR_FRAME_MAX];
	uart_event_t e;

	for (;;) {
		if (xQueueReceive(uart_events, &e, portMAX_DELAY) != pdTRUE) {
			continue;
		}
		if (port == CONSOLE) {
			stay_awake(); /* also after UART_WAKEUP, which comes without a byte */
		}
		if (e.type == UART_FIFO_OVF || e.type == UART_BUFFER_FULL) {
			uart_flush_input(port);
			xQueueReset(uart_events);
			continue;
		}
		for (;;) {
			const int len = uart_read_bytes(port, data, sizeof(data), 0);

			if (len <= 0) {
				break;
			}
			post(BYTES, NULL, 0, data, (size_t)len, true);
		}
	}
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

	/* With room for what we say, so that nobody waits for it. */
	ESP_ERROR_CHECK(uart_driver_install(port, 1024, 2048, 16, &uart_events, ESP_INTR_FLAG_IRAM));
	ESP_ERROR_CHECK(uart_param_config(port, &cfg));
	ESP_ERROR_CHECK(uart_set_pin(port, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
	ESP_ERROR_CHECK(xTaskCreate(listen_to_uart, "uart", 3072, NULL, 12, NULL) == pdPASS ? ESP_OK : ESP_FAIL);
}

static void on_light(void *ctx, bool on)
{
	gpio_set_level(LIGHT, !on);
	air_light(ctx, on);
}

static bool on_mains(void *ctx)
{
	return air_mains(gpio_get_level(MAINS_OK));
}

/* What makes the modem do something is a low level. */
static void on_modem_reset(void *ctx, bool on)
{
	gpio_set_level(MODEM_RESETN, !on);
	air_pin('R', on);
}

static void on_modem_request(void *ctx, bool on)
{
	gpio_set_level(MODEM_T_REQ, !on);
	air_pin('T', on);
}

static void on_modem_write(void *ctx, const uint8_t *data, size_t len, bool command)
{
	if (command) {
		uart_write_bytes(MODEM, data, 1);
		uart_wait_tx_done(MODEM, pdMS_TO_TICKS(20)); /* it takes 0.2 */
		on_modem_request(ctx, false);
		data++;
		len--;
	}
	uart_write_bytes(MODEM, data, len);
}

static void begin_modem(void)
{
	const gpio_config_t pins = {.pin_bit_mask = 1ull << MODEM_RESETN | 1ull << MODEM_T_REQ, .mode = GPIO_MODE_OUTPUT};

	gpio_set_level(MODEM_RESETN, 0);
	gpio_set_level(MODEM_T_REQ, 1);
	ESP_ERROR_CHECK(gpio_config(&pins));
	begin_uart(MODEM, 57600, MODEM_RXD, MODEM_TXD);
}

static void begin_light(void)
{
	const gpio_config_t in = {.pin_bit_mask = 1ull << MAINS_OK, .mode = GPIO_MODE_INPUT};

	ESP_ERROR_CHECK(gpio_config(&in));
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
	case KEYS_FOUND:
		gn_unit_keys_found(&unit, e->data, e->strength);
		break;
	case KEYS_CODE:
		{
			uint32_t code;

			memcpy(&code, e->data, sizeof(code));
			gn_unit_keys_code(&unit, code);
		}
		break;
	case KEYS_STEP:
		gn_unit_keys_step(&unit, (enum gn_keys_step)e->data[0]);
		break;
	case KEYS_HERE:
		{
			struct gn_hid_map map;

			memcpy(&map, e->data, sizeof(map));
			gn_unit_keys_here(&unit, &map);
		}
		break;
	case KEYS_REPORT:
		gn_unit_keys_report(&unit, e->data[0], e->data + 1, e->len - 1u, now());
		break;
#else
	case BYTES:
		gn_unit_modem(&unit, e->data, e->len, now());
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
		.random = air_random,
		.mesh_send = air_mesh_send,
		.link_send = air_link_send,
		.write = on_write,
		.scan = air_scan,
		.join = air_join,
		.leave = air_leave,
		.listen = air_listen,
#ifndef CONFIG_GRIDNET_ADAPTER
		.keys_seek = keys_seek,
		.keys_choose = keys_choose,
		.keys_stop = keys_stop,
		.keys_forget = keys_forget,
#endif
		.restart = on_restart,
		.serve = air_serve,
		.light = on_light,
		.mains = on_mains,
		.modem_reset = on_modem_reset,
		.modem_request = on_modem_request,
		.modem_write = on_modem_write,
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
		begin_uart(CONSOLE, 115200, GPIO_NUM_21, GPIO_NUM_20);
		begin_sleep(); /* the driver would forget what is set before */
#ifndef CONFIG_GRIDNET_ADAPTER
		keys_begin();
#endif
	} else {
		begin_modem();
	}
	if (xTaskCreate(everything, "gridnet", STACK, NULL, 5, NULL) != pdPASS) {
		abort();
	}
}
