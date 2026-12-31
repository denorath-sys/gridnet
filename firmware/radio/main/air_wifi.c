/* SPDX-License-Identifier: GPL-3.0-only */
/* The radio itself. There is no IP on the link: its frames carry our packets directly, under an
 * Ethernet type that is reserved for experiments. So nothing on it can be reached that we have not
 * written ourselves. */
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_mac.h"
#include "esp_now.h"
#include "esp_pm.h"
#include "esp_private/wifi.h"
#include "esp_random.h"
#include "esp_wifi.h"

#include "air.h"

#define ETHER_HEAD 14
#define ETHER_TYPE 0x88B5
#define HIDDEN_NAME "GRIDNET"

static const uint8_t everybody[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static wifi_interface_t iface;
static uint8_t own_mac[6];
static uint8_t adapter_mac[6];
static volatile bool associated; /* or trying to */
static volatile bool leaving;	 /* we asked for the next WIFI_EVENT_STA_DISCONNECTED ourselves */

/* These two are called by Wi-Fi's own task, which must not be kept waiting. */
static void on_mesh(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
	/* What is meant for one of us alone is not ours: we only send to everybody. */
	if (len > 0 && len <= AIR_FRAME_MAX && !memcmp(info->des_addr, everybody, 6)) {
		post(MESH_FRAME, NULL, (int8_t)info->rx_ctrl->rssi, data, (size_t)len, false);
	}
}

static void on_mesh_sent(const uint8_t *mac, esp_now_send_status_t status)
{
	post(MESH_SENT, NULL, 0, NULL, 0, false);
}

static esp_err_t on_link(void *buffer, uint16_t len, void *eb)
{
	const uint8_t *p = buffer;

	if (len > ETHER_HEAD && len <= ETHER_HEAD + AIR_FRAME_MAX && p[12] == ETHER_TYPE >> 8 &&
	    p[13] == (ETHER_TYPE & 0xFF) && !memcmp(p, own_mac, 6)) {
		post(LINK_FRAME, p + 6, 0, p + ETHER_HEAD, len - ETHER_HEAD, false);
	}
	esp_wifi_internal_free_rx_buffer(eb);
	return ESP_OK;
}

/* Called by the event loop's task, which may wait. */
static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
	switch (id) {
	case WIFI_EVENT_SCAN_DONE:
		{
			wifi_ap_record_t ap;

			while (esp_wifi_scan_get_ap_record(&ap) == ESP_OK) {
				if (ap.authmode >= WIFI_AUTH_WPA2_PSK) {
					post(NETWORK_FOUND, NULL, ap.rssi, ap.ssid, strlen((char *)ap.ssid) + 1, true);
				}
			}
			esp_wifi_clear_ap_list();
			post(SCAN_DONE, NULL, 0, NULL, 0, true);
		}
		break;
	case WIFI_EVENT_STA_CONNECTED:
		memcpy(adapter_mac, ((wifi_event_sta_connected_t *)data)->bssid, 6);
		leaving = false;
		esp_wifi_internal_reg_rxcb(WIFI_IF_STA, on_link);
		post(LINK_JOINED, NULL, 0, NULL, 0, true);
		break;
	case WIFI_EVENT_STA_DISCONNECTED:
		if (leaving) {
			leaving = false;
			break;
		}
		associated = false;
		post(LINK_LOST, NULL, 0, NULL, 0, true);
		break;
	case WIFI_EVENT_AP_START:
		esp_wifi_internal_reg_rxcb(WIFI_IF_AP, on_link);
		break;
	default:
		break;
	}
}

static void network(wifi_config_t *cfg, const char *name, const char *passphrase, bool hidden)
{
	memset(cfg, 0, sizeof(*cfg));
	strlcpy((char *)cfg->ap.ssid, name, sizeof(cfg->ap.ssid));
	strlcpy((char *)cfg->ap.password, passphrase, sizeof(cfg->ap.password));
	cfg->ap.ssid_len = (uint8_t)strlen(name);
	cfg->ap.ssid_hidden = hidden;
	cfg->ap.channel = AIR_CHANNEL;
	cfg->ap.authmode = WIFI_AUTH_WPA2_PSK;
	cfg->ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
	cfg->ap.pmf_cfg.capable = true;
	cfg->ap.pmf_cfg.required = true;
	cfg->ap.max_connection = 8;
	cfg->ap.beacon_interval = 100;
	cfg->ap.dtim_period = 3; /* a sleeping Terminal wakes up as often: every 0.3 s */
}

void air_begin(bool adapter)
{
	const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
	esp_now_peer_info_t peer = {0};
	wifi_config_t cfg;

	iface = adapter ? WIFI_IF_AP : WIFI_IF_STA;
	ESP_ERROR_CHECK(esp_event_loop_create_default());
	ESP_ERROR_CHECK(esp_wifi_init(&init));
	ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
	ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
	ESP_ERROR_CHECK(esp_wifi_set_country_code("01", true)); /* what is allowed everywhere */
	ESP_ERROR_CHECK(esp_wifi_set_mode(adapter ? WIFI_MODE_AP : WIFI_MODE_STA));
	if (adapter) {
		/* ESP-NOW needs a network, and it has none yet. This is one that nobody can enter. */
		char passphrase[33];
		uint8_t random[16];

		esp_fill_random(random, sizeof(random));
		for (unsigned i = 0; i < 16; i++) {
			snprintf(passphrase + 2 * i, 3, "%02x", random[i]);
		}
		network(&cfg, HIDDEN_NAME, passphrase, true);
		ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &cfg));
	}
	ESP_ERROR_CHECK(esp_wifi_start());
	ESP_ERROR_CHECK(esp_wifi_set_bandwidth(iface, WIFI_BW_HT20));
	ESP_ERROR_CHECK(esp_wifi_get_mac(iface, own_mac));
	if (adapter) {
		ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
		ESP_ERROR_CHECK(esp_wifi_set_inactive_time(WIFI_IF_AP, 30));
	} else {
		ESP_ERROR_CHECK(esp_wifi_set_channel(AIR_CHANNEL, WIFI_SECOND_CHAN_NONE));
	}
	ESP_ERROR_CHECK(esp_now_init());
	ESP_ERROR_CHECK(esp_now_register_recv_cb(on_mesh));
	ESP_ERROR_CHECK(esp_now_register_send_cb(on_mesh_sent));
	memcpy(peer.peer_addr, everybody, 6);
	peer.ifidx = iface;
	ESP_ERROR_CHECK(esp_now_add_peer(&peer));
}

void air_mesh_send(void *ctx, const uint8_t *data, size_t len)
{
	if (esp_now_send(everybody, data, len) != ESP_OK) {
		post(MESH_SENT, NULL, 0, NULL, 0, false);
	}
}

void air_link_send(void *ctx, const uint8_t *mac, const uint8_t *data, size_t len)
{
	uint8_t frame[ETHER_HEAD + AIR_FRAME_MAX];

	if (len > AIR_FRAME_MAX) {
		return;
	}
	memcpy(frame, mac ? mac : adapter_mac, 6);
	memcpy(frame + 6, own_mac, 6);
	frame[12] = ETHER_TYPE >> 8;
	frame[13] = ETHER_TYPE & 0xFF;
	memcpy(frame + ETHER_HEAD, data, len);
	esp_wifi_internal_tx(iface, frame, (uint16_t)(ETHER_HEAD + len)); /* or it is lost, as any may be */
}

void air_scan(void *ctx)
{
	const wifi_scan_config_t cfg = {.channel = AIR_CHANNEL, .scan_time.active = {.min = 60, .max = 120}};

	if (esp_wifi_scan_start(&cfg, false) != ESP_OK) {
		post(SCAN_DONE, NULL, 0, NULL, 0, false);
	}
}

void air_leave(void *ctx)
{
	if (associated) {
		associated = false;
		leaving = true;
		esp_wifi_disconnect();
	}
}

void air_join(void *ctx, const char *name, const char *passphrase)
{
	wifi_config_t cfg = {0};

	air_leave(ctx);
	strlcpy((char *)cfg.sta.ssid, name, sizeof(cfg.sta.ssid));
	strlcpy((char *)cfg.sta.password, passphrase, sizeof(cfg.sta.password));
	cfg.sta.channel = AIR_CHANNEL;
	cfg.sta.scan_method = WIFI_FAST_SCAN;
	cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
	cfg.sta.pmf_cfg.capable = true;
	cfg.sta.pmf_cfg.required = true;
	associated = true;
	if (esp_wifi_set_config(WIFI_IF_STA, &cfg) != ESP_OK || esp_wifi_connect() != ESP_OK) {
		associated = false;
		post(LINK_LOST, NULL, 0, NULL, 0, false);
	}
}

/* With an Adapter the radio wakes up for its beacons only, and the whole chip sleeps with it. On the
 * mesh gn_rhythm says when to listen. Unless told otherwise, ESP-NOW keeps the radio on all the time,
 * also with an Adapter; sending does not need it. */
void air_listen(void *ctx, bool always)
{
#ifdef CONFIG_PM_ENABLE
	static esp_pm_lock_handle_t lock;
	static bool locked;

	if (!lock) {
		ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "mesh", &lock));
	}
	if (always != locked) {
		locked = always;
		ESP_ERROR_CHECK(always ? esp_pm_lock_acquire(lock) : esp_pm_lock_release(lock));
	}
#endif
	esp_wifi_set_ps(always ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
	ESP_ERROR_CHECK(esp_now_set_wake_window(always ? UINT16_MAX : 0));
}

void air_serve(void *ctx, const char *name, const char *passphrase)
{
	wifi_config_t cfg;

	network(&cfg, name, passphrase, false);
	esp_wifi_set_config(WIFI_IF_AP, &cfg);
}

void air_light(void *ctx, bool on)
{
}

void air_pin(char which, bool low)
{
}

void air_random(void *ctx, uint8_t *out, size_t len)
{
	esp_fill_random(out, len); /* real randomness, because the radio is on */
}

bool air_mains(bool pin)
{
	return pin;
}
