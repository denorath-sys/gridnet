/* SPDX-License-Identifier: GPL-3.0-only */
/* The Bluetooth keyboard of a Terminal: NimBLE as a central, and HID over GATT (HOGP 1.0). What
 * is typed then goes to ../../src/console/wireless.c.
 *
 * Only a keyboard on which the user has typed six digits that our screen showed is ever listened
 * to, and only with Secure Connections (Bluetooth 4.2): with the older pairing, whoever hears it
 * can work out the digits and then read every key.
 *
 * Without a keyboard Bluetooth is off, controller and all. There are two tasks: the functions of
 * air.h are called by the one that does everything, all others by NimBLE's own. */
#include "sdkconfig.h"

#include "air.h"

#if CONFIG_BT_NIMBLE_ENABLED
#include <string.h>

#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs.h"

#define HID_SERVICE 0x1812
#define REPORT_MAP 0x2A4B
#define REPORT 0x2A4D
#define REPORT_REFERENCE 0x2908
#define SETTINGS 0x2902
#define LOOKS_LIKE_HID 0x03C0
#define LOOKS_LIKE_KEYBOARD 0x03C1

#define REPORTS 12
#define MAP_MAX 1024
#define REPORT_MAX 64
#define PAIR_WITHIN 10000 /* ms, until it answers */
#define ENCRYPT_WITHIN 10000 /* or the digits must be there */
#define TYPE_WITHIN 60000
#define TELL_WITHIN 20000 /* what it is like */
#define WAIT_FIRST 2000	  /* ms, before the next try with one that does not know us */
#define WAIT_LONGEST 6	  /* that many times twice as long: two minutes */

/* While it is away: listen for 30 ms in every second. A keyboard that has something to say calls
 * for a second and more. */
#define SELDOM 1600 /* in units of 0.625 ms */
#define A_MOMENT 48
#define OFTEN 160 /* somebody is waiting */
/* Between two meetings, in units of 1.25 ms: 30 to 50 ms. */
#define MEET_MIN 24
#define MEET_MAX 40

void ble_store_config_init(void);

static bool running;	  /* only for the first task */
static bool synced;
static struct ble_npl_event command;
static struct ble_npl_callout wait; /* until the next try, or how long this one may take */
static SemaphoreHandle_t obeyed;
static enum { SEEK, CHOOSE, STOP, FORGET } order;

static bool has_keyboard; /* it is stored */
static ble_addr_t keyboard, chosen;
static bool seeking, choosing, pairing; /* `pairing`: the connection, or the try, is for that */
static enum { APART, CALLING, TOGETHER } link;
static uint16_t conn;
static uint8_t failures;
static bool is_here;

/* What we know about it, until we restart: then the first key counts at once. */
static struct {
	bool valid;
	ble_addr_t whose;
	struct gn_hid_map map;
	uint8_t count;
	struct {
		uint16_t value, end, settings, reference;
		uint8_t number, type;
	} report[REPORTS];
} known;
static uint16_t service_start, service_end, map_handle;
static uint8_t map_text[MAP_MAX];
static size_t map_len;
static unsigned step; /* which report it is about */

static void go_on(void);

/* The other task may be waiting for this one, so not for ever. */
static void say(uint8_t what, const uint8_t *id, int8_t number, const void *data, size_t len)
{
	for (int i = 0; i < 20 && !post(what, id, number, data, len, false); i++) {
		vTaskDelay(pdMS_TO_TICKS(10));
	}
}

static void say_step(enum gn_keys_step s)
{
	const uint8_t v = (uint8_t)s;

	say(KEYS_STEP, NULL, 0, &v, 1);
}

static bool same(const ble_addr_t *a, const ble_addr_t *b)
{
	return !ble_addr_cmp(a, b);
}

static void not_longer_than(uint32_t ms)
{
	ble_npl_callout_reset(&wait, ble_npl_time_ms_to_ticks32(ms)); /* not the ticks of FreeRTOS */
}

/* ---------------------------------- flash --------------------------------- */

/* Which one is ours. Its keys are in NimBLE's own part of nvs. */
static bool store(const ble_addr_t *a)
{
	nvs_handle_t h;
	esp_err_t e;

	if (nvs_open("gridnet", NVS_READWRITE, &h) != ESP_OK) {
		return false;
	}
	e = a ? nvs_set_blob(h, "keyboard", a, sizeof(*a)) : nvs_erase_key(h, "keyboard");
	if (e == ESP_OK) {
		e = nvs_commit(h);
	}
	nvs_close(h);
	return e == ESP_OK;
}

static bool load(ble_addr_t *a)
{
	size_t len = sizeof(*a);
	nvs_handle_t h;
	esp_err_t e;

	if (nvs_open("gridnet", NVS_READONLY, &h) != ESP_OK) {
		return false;
	}
	e = nvs_get_blob(h, "keyboard", a, &len);
	nvs_close(h);
	return e == ESP_OK && len == sizeof(*a);
}

/* Everybody but this one. */
static void forget_others(const ble_addr_t *but)
{
	ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
	int count = 0;

	if (ble_store_util_bonded_peers(peers, &count, CONFIG_BT_NIMBLE_MAX_BONDS)) {
		return;
	}
	for (int i = 0; i < count; i++) {
		if (!but || !same(&peers[i], but)) {
			ble_store_util_delete_peer(&peers[i]);
		}
	}
}

/* ------------------------------ one by one -------------------------------- */

static void part(void)
{
	is_here = false;
	if (link == TOGETHER) {
		ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
	} else if (link == CALLING) {
		ble_gap_conn_cancel();
	}
}

/* It will not be this one. */
static void give_up(enum gn_keys_step why)
{
	struct ble_gap_conn_desc d;

	if (pairing && link == TOGETHER && !ble_gap_conn_find(conn, &d)) {
		ble_store_util_delete_peer(&d.peer_id_addr);
	}
	if (choosing) {
		choosing = false;
		say_step(why);
	}
	part();
}

static void here(void)
{
	struct ble_gap_conn_desc d;

	if (ble_gap_conn_find(conn, &d)) {
		return; /* BLE_GAP_EVENT_DISCONNECT comes */
	}
	if (pairing) {
		if (!store(&d.peer_id_addr)) {
			give_up(GN_KEYS_UNSTORED);
			return;
		}
		has_keyboard = true;
		keyboard = d.peer_id_addr;
		forget_others(&keyboard);
		pairing = choosing = false;
	}
	known.valid = true;
	known.whose = d.peer_id_addr;
	failures = 0;
	is_here = true;
	ble_npl_callout_stop(&wait);
	say(KEYS_HERE, NULL, 0, &known.map, sizeof(known.map));
}

static bool has_keys(uint8_t number)
{
	for (unsigned i = 0; i < known.map.count; i++) {
		if (known.map.field[i].report == number) {
			return true;
		}
	}
	return false;
}

static int on_written(uint16_t c, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg);

/* Ask for those reports that hold keys. */
static void subscribe(void)
{
	static const uint8_t on[2] = {1, 0};

	for (; step < known.count; step++) {
		if (known.report[step].settings && known.report[step].type == 1 && has_keys(known.report[step].number)) {
			if (ble_gattc_write_flat(conn, known.report[step].settings, on, sizeof(on), on_written, NULL)) {
				part();
			}
			return;
		}
	}
	here();
}

static int on_written(uint16_t c, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg)
{
	if (e->status) {
		give_up(GN_KEYS_UNSUITABLE);
		return 0;
	}
	step++;
	subscribe();
	return 0;
}

static void look_at_report(void);

static int on_reference(uint16_t c, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg)
{
	uint8_t v[2];

	if (!e->status && a && !ble_hs_mbuf_to_flat(a->om, v, sizeof(v), NULL) && OS_MBUF_PKTLEN(a->om) == 2) {
		known.report[step].number = v[0];
		known.report[step].type = v[1];
	}
	step++;
	look_at_report();
	return 0;
}

static int on_descriptor(uint16_t c, const struct ble_gatt_error *e, uint16_t value, const struct ble_gatt_dsc *d, void *arg)
{
	if (!e->status) {
		if (ble_uuid_u16(&d->uuid.u) == SETTINGS) {
			known.report[step].settings = d->handle;
		} else if (ble_uuid_u16(&d->uuid.u) == REPORT_REFERENCE) {
			known.report[step].reference = d->handle;
		}
		return 0;
	}
	if (e->status == BLE_HS_EDONE && known.report[step].reference) {
		if (ble_gattc_read(c, known.report[step].reference, on_reference, NULL)) {
			part();
		}
		return 0;
	}
	step++;
	look_at_report();
	return 0;
}

static void look_at_report(void)
{
	while (step < known.count && known.report[step].end <= known.report[step].value) {
		step++;
	}
	if (step == known.count) {
		step = 0;
		subscribe();
	} else if (ble_gattc_disc_all_dscs(conn, known.report[step].value, known.report[step].end, on_descriptor, NULL)) {
		part();
	}
}

static int on_map(uint16_t c, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg)
{
	if (!e->status && a) {
		uint16_t len = 0;

		if (OS_MBUF_PKTLEN(a->om) > MAP_MAX - map_len || ble_hs_mbuf_to_flat(a->om, map_text + map_len, (uint16_t)(MAP_MAX - map_len), &len)) {
			give_up(GN_KEYS_UNSUITABLE);
			return BLE_HS_EAPP;
		}
		map_len += len;
		return 0;
	}
	if (e->status != BLE_HS_EDONE || !gn_hid_read(&known.map, map_text, map_len)) {
		give_up(GN_KEYS_UNSUITABLE);
		return 0;
	}
	step = 0;
	look_at_report();
	return 0;
}

static int on_characteristic(uint16_t c, const struct ble_gatt_error *e, const struct ble_gatt_chr *chr, void *arg)
{
	const uint16_t what = !e->status ? ble_uuid_u16(&chr->uuid.u) : 0;

	if (e->status) {
		map_len = 0;
		if (e->status != BLE_HS_EDONE || !map_handle || !known.count || ble_gattc_read_long(c, map_handle, 0, on_map, NULL)) {
			give_up(GN_KEYS_UNSUITABLE);
		}
		return 0;
	}
	if (known.count && known.report[known.count - 1].end == service_end) {
		known.report[known.count - 1].end = (uint16_t)(chr->def_handle - 1);
	}
	if (what == REPORT_MAP) {
		map_handle = chr->val_handle;
	} else if (what == REPORT && chr->properties & BLE_GATT_CHR_PROP_NOTIFY && known.count < REPORTS) {
		known.report[known.count].value = chr->val_handle;
		known.report[known.count].end = service_end;
		known.report[known.count++].type = 1;
	}
	return 0;
}

static int on_service(uint16_t c, const struct ble_gatt_error *e, const struct ble_gatt_svc *s, void *arg)
{
	if (!e->status) {
		if (!service_start) {
			service_start = s->start_handle;
			service_end = s->end_handle;
		}
	} else if (e->status != BLE_HS_EDONE || !service_start ||
		   ble_gattc_disc_all_chrs(c, service_start, service_end, on_characteristic, NULL)) {
		give_up(GN_KEYS_UNSUITABLE);
	}
	return 0;
}

/* The connection is encrypted, with the keys of somebody who has typed our digits. */
static void look_at_it(const ble_addr_t *whose)
{
	static const ble_uuid16_t hid = BLE_UUID16_INIT(HID_SERVICE);

	step = 0;
	not_longer_than(TELL_WITHIN);
	if (known.valid && same(&known.whose, whose)) {
		subscribe();
		return;
	}
	memset(&known, 0, sizeof(known));
	service_start = map_handle = 0;
	ble_gattc_exchange_mtu(conn, NULL, NULL);
	if (ble_gattc_disc_svc_by_uuid(conn, &hid.u, on_service, NULL)) {
		part();
	}
}

/* ------------------------------- the radio -------------------------------- */

static void found(const struct ble_gap_disc_desc *d)
{
	struct ble_hs_adv_fields f;
	uint8_t id[GN_FOUND_ID] = {d->addr.type};
	bool hid = false;

	if ((d->event_type != BLE_HCI_ADV_RPT_EVTYPE_ADV_IND && d->event_type != BLE_HCI_ADV_RPT_EVTYPE_DIR_IND) ||
	    ble_hs_adv_parse_fields(&f, d->data, d->length_data)) {
		return;
	}
	for (unsigned i = 0; i < f.num_uuids16; i++) {
		hid = hid || ble_uuid_u16(&f.uuids16[i].u) == HID_SERVICE;
	}
	if (f.appearance_is_present) { /* a mouse is not what we want */
		hid = f.appearance == LOOKS_LIKE_KEYBOARD || (hid && f.appearance == LOOKS_LIKE_HID);
	}
	/* The others belong to somebody and call for their own computer. */
	if (hid && f.flags & (BLE_HS_ADV_F_DISC_LTD | BLE_HS_ADV_F_DISC_GEN)) {
		memcpy(id + 1, d->addr.val, 6);
		say(KEYS_FOUND, NULL, d->rssi, id, sizeof(id));
	}
}

static void begin_pairing(void)
{
	struct ble_gap_conn_desc d;

	/* If it asks to be paired again, it has forgotten what we had. */
	if (!ble_gap_conn_find(conn, &d)) {
		ble_store_util_delete_peer(&d.peer_id_addr);
		if (has_keyboard && same(&keyboard, &d.peer_id_addr)) {
			has_keyboard = false;
			store(NULL);
			say_step(GN_KEYS_NONE);
		}
		if (known.valid && same(&known.whose, &d.peer_id_addr)) {
			known.valid = false;
		}
	}
}

static void show_code(const struct ble_gap_event *e)
{
	struct ble_sm_io io = {.action = BLE_SM_IOACT_DISP};
	uint32_t r;

	if (!pairing || !choosing || e->passkey.params.action != BLE_SM_IOACT_DISP) {
		give_up(GN_KEYS_REFUSED);
		return;
	}
	do {
		r = esp_random();
	} while (r >= 4294000000u); /* so that all are as likely */
	io.passkey = r % 1000000;
	if (ble_sm_inject_io(conn, &io)) {
		give_up(GN_KEYS_REFUSED);
	} else {
		not_longer_than(TYPE_WITHIN);
		say(KEYS_CODE, NULL, 0, &io.passkey, sizeof(io.passkey));
	}
}

static void on_encrypted(int status)
{
	struct ble_gap_conn_desc d;

	if (!status && !ble_gap_conn_find(conn, &d) && d.sec_state.encrypted && d.sec_state.authenticated && d.sec_state.bonded &&
	    d.sec_state.key_size == 16 && (pairing ? choosing : has_keyboard && same(&keyboard, &d.peer_id_addr))) {
		look_at_it(&d.peer_id_addr);
	} else {
		give_up(GN_KEYS_REFUSED);
	}
}

static void on_report(const struct ble_gap_event *e)
{
	uint8_t data[1 + REPORT_MAX];
	uint16_t len = 0;

	if (!is_here || e->notify_rx.conn_handle != conn) {
		return;
	}
	for (unsigned i = 0; i < known.count; i++) {
		if (known.report[i].value == e->notify_rx.attr_handle && known.report[i].type == 1) {
			data[0] = known.report[i].number;
			ble_hs_mbuf_to_flat(e->notify_rx.om, data + 1, REPORT_MAX, &len); /* or as much of it */
			say(KEYS_REPORT, NULL, 0, data, 1u + len);
			return;
		}
	}
}

static int on_gap(struct ble_gap_event *e, void *arg)
{
	switch (e->type) {
	case BLE_GAP_EVENT_DISC:
		if (seeking) {
			found(&e->disc);
		}
		break;
	case BLE_GAP_EVENT_CONNECT:
		if (e->connect.status) {
			link = APART;
			if (pairing) {
				give_up(GN_KEYS_REFUSED);
			}
			pairing = false;
			go_on();
			break;
		}
		link = TOGETHER;
		conn = e->connect.conn_handle;
		/* NimBLE does not tell when it refuses the older pairing, among others. */
		not_longer_than(ENCRYPT_WITHIN);
		if (pairing) {
			begin_pairing();
		}
		if ((pairing && !choosing) || ble_gap_security_initiate(conn)) {
			give_up(GN_KEYS_REFUSED);
		}
		break;
	case BLE_GAP_EVENT_DISCONNECT:
		link = APART;
		if (pairing) {
			give_up(GN_KEYS_REFUSED);
		} else if (has_keyboard) {
			say_step(GN_KEYS_AWAY);
		}
		failures = (uint8_t)(is_here || pairing ? 0 : failures + (failures < WAIT_LONGEST));
		is_here = pairing = false;
		if (failures) {
			not_longer_than(WAIT_FIRST << (failures - 1));
		} else {
			ble_npl_callout_stop(&wait);
			go_on();
		}
		break;
	case BLE_GAP_EVENT_PASSKEY_ACTION:
		show_code(e);
		break;
	case BLE_GAP_EVENT_ENC_CHANGE:
		on_encrypted(e->enc_change.status);
		break;
	case BLE_GAP_EVENT_REPEAT_PAIRING:
		return BLE_GAP_REPEAT_PAIRING_IGNORE;
	case BLE_GAP_EVENT_NOTIFY_RX:
		on_report(e);
		break;
	case BLE_GAP_EVENT_CONN_UPDATE_REQ:
	case BLE_GAP_EVENT_L2CAP_UPDATE_REQ:
		/* More often than that costs our battery, and nobody types so fast. */
		if (e->conn_update_req.peer_params->itvl_max < MEET_MIN) {
			return BLE_ERR_CONN_PARMS;
		}
		if (e->type == BLE_GAP_EVENT_CONN_UPDATE_REQ) {
			*e->conn_update_req.self_params = *e->conn_update_req.peer_params;
			if (e->conn_update_req.self_params->itvl_min < MEET_MIN) {
				e->conn_update_req.self_params->itvl_min = MEET_MIN;
			}
		}
		break;
	default:
		break;
	}
	return 0;
}

/* Do whatever is the next thing to be done, if nothing is under way. */
static void go_on(void)
{
	const bool all = choosing || seeking;
	struct ble_gap_conn_params p = {
		.scan_itvl = all ? OFTEN : SELDOM, .scan_window = all ? OFTEN : A_MOMENT, .itvl_min = MEET_MIN, .itvl_max = MEET_MAX,
		.supervision_timeout = 200, /* 2 s: until then a key that was down stays so */
	};
	const struct ble_gap_disc_params look = {.itvl = OFTEN, .window = OFTEN / 2, .passive = 1};
	uint8_t own;

	if (!synced || ble_hs_id_infer_auto(0, &own)) {
		return;
	}
	if (!seeking && ble_gap_disc_active()) {
		ble_gap_disc_cancel();
	}
	if (link == CALLING && (seeking || choosing) && !pairing) {
		ble_gap_conn_cancel(); /* and BLE_GAP_EVENT_CONNECT leads back to here */
	} else if (link == TOGETHER && choosing && !pairing) {
		part();
	} else if (link == APART && seeking) {
		if (!ble_gap_disc_active()) {
			ble_gap_disc(own, BLE_HS_FOREVER, &look, on_gap, NULL);
		}
	} else if (link == TOGETHER && seeking && !ble_gap_disc_active()) {
		ble_gap_disc(own, BLE_HS_FOREVER, &look, on_gap, NULL);
	} else if (link == APART && (choosing || has_keyboard)) {
		pairing = choosing;
		link = CALLING;
		if (ble_gap_connect(own, choosing ? &chosen : &keyboard, choosing ? PAIR_WITHIN : BLE_HS_FOREVER, &p, on_gap, NULL)) {
			link = APART;
			if (pairing) {
				pairing = false;
				give_up(GN_KEYS_REFUSED);
			}
			not_longer_than(WAIT_FIRST);
		}
	}
}

/* ------------------------------ the two tasks ----------------------------- */

static void on_time(struct ble_npl_event *e)
{
	if (link == APART) {
		go_on();
	} else if (link == TOGETHER && !is_here) {
		give_up(GN_KEYS_REFUSED);
	}
}

static void on_command(struct ble_npl_event *e)
{
	seeking = order == SEEK;
	choosing = order == CHOOSE;
	if (order != SEEK && order != CHOOSE && pairing) {
		give_up(GN_KEYS_REFUSED);
	}
	if (order == FORGET) {
		has_keyboard = known.valid = false;
		store(NULL);
		part();
		forget_others(NULL);
	}
	failures = 0;
	go_on(); /* now, and not after the next wait */
	xSemaphoreGive(obeyed);
}

static void on_sync(void)
{
	synced = ble_hs_util_ensure_addr(0) == 0;
	link = APART;
	forget_others(has_keyboard ? &keyboard : NULL); /* what a power cut has left */
	go_on();
}

static void on_reset(int reason)
{
	synced = false;
	link = APART;
	is_here = pairing = false;
}

static void host(void *arg)
{
	nimble_port_run();
	nimble_port_freertos_deinit();
}

static bool begin(void)
{
	if (running) {
		return true;
	}
	if (nimble_port_init() != ESP_OK) {
		return false;
	}
	synced = seeking = choosing = pairing = is_here = false;
	link = APART;
	failures = 0;
	ble_hs_cfg.sync_cb = on_sync;
	ble_hs_cfg.reset_cb = on_reset;
	ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
	ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
	ble_hs_cfg.sm_bonding = 1;
	ble_hs_cfg.sm_mitm = 1;
	ble_hs_cfg.sm_sc = 1;
	ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
	ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
	ble_store_config_init();
	ble_npl_event_init(&command, on_command, NULL);
	ble_npl_callout_init(&wait, nimble_port_get_dflt_eventq(), on_time, NULL);
	nimble_port_freertos_init(host);
	running = true;
	return true;
}

static void end(void)
{
	if (running) {
		nimble_port_stop();
		ble_npl_callout_deinit(&wait);
		ble_npl_event_deinit(&command);
		nimble_port_deinit();
		running = false;
	}
}

static void tell(int what)
{
	order = what;
	ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &command);
	xSemaphoreTake(obeyed, portMAX_DELAY);
}

void keys_seek(void *ctx)
{
	const uint8_t no = GN_KEYS_REFUSED;

	if (begin()) {
		tell(SEEK);
	} else {
		post(KEYS_STEP, NULL, 0, &no, 1, false);
	}
}

void keys_choose(void *ctx, const uint8_t *id)
{
	if (running) {
		chosen.type = id[0];
		memcpy(chosen.val, id + 1, 6);
		tell(CHOOSE);
	}
}

void keys_stop(void *ctx)
{
	if (running) {
		tell(STOP);
	}
	if (running && !has_keyboard) {
		end();
		if (has_keyboard) { /* just now */
			begin();
		}
	}
}

void keys_forget(void *ctx)
{
	const uint8_t none = GN_KEYS_NONE;

	if (running) {
		tell(FORGET);
		end();
	}
	post(KEYS_STEP, NULL, 0, &none, 1, false); /* it may have said something else just before */
}

void keys_begin(void)
{
	const uint8_t away = GN_KEYS_AWAY;

	obeyed = xSemaphoreCreateBinary();
	has_keyboard = load(&keyboard);
	if (has_keyboard) {
		post(KEYS_STEP, NULL, 0, &away, 1, false);
		begin();
	}
}
#endif
