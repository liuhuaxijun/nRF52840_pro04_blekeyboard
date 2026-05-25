#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <bluetooth/services/hids.h>
#include <zephyr/bluetooth/addr.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/services/bas.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "battery.h"
#include "ble_hid_transport.h"
#include "hid_keymap.h"
#include "hid_report_builder.h"

LOG_MODULE_REGISTER(ble_hid_transport, LOG_LEVEL_INF);

#define BASE_USB_HID_SPEC_VERSION 0x0101
#define BLE_HID_REPORT_QUEUE_LEN 16
#define BLE_HID_THREAD_STACK_SIZE 2048
#define BLE_HID_THREAD_PRIORITY 5
#define BLE_HID_ADV_NAME_MAX 29
#define BLE_HID_ADV_RESTART_DELAY_MS 250

enum ble_hid_report_type {
	BLE_HID_REPORT_KEYBOARD,
	BLE_HID_REPORT_CONSUMER,
};

struct ble_hid_report_msg {
	enum ble_hid_report_type type;
	uint8_t len;
	uint8_t data[HID_KEYBOARD_REPORT_SIZE - 1];
};

enum ble_hid_state_bit {
	BLE_HID_BT_READY,
	BLE_HID_ADV_ACTIVE,
	BLE_HID_START_REQUESTED,
	BLE_HID_KEYBOARD_NOTIFY,
	BLE_HID_CONSUMER_NOTIFY,
	BLE_HID_BOOT_KEYBOARD_NOTIFY,
	BLE_HID_BOOT_MODE,
	BLE_HID_WARN_NOT_READY,
	BLE_HID_WARN_KEYBOARD_NOTIFY,
	BLE_HID_WARN_CONSUMER_NOTIFY,
	BLE_HID_ROTATE_IDENTITY,
};

BT_HIDS_DEF(hids_obj,
	    HID_KEYBOARD_REPORT_SIZE - 1,
	    HID_CONSUMER_REPORT_SIZE - 1);

K_MSGQ_DEFINE(ble_report_msgq, sizeof(struct ble_hid_report_msg),
	      BLE_HID_REPORT_QUEUE_LEN, 1);
K_SEM_DEFINE(ble_report_done_sem, 1, 1);

static struct bt_conn *current_conn;
static atomic_t ble_hid_state;
static uint8_t adv_id = BT_ID_DEFAULT;
static uint8_t adv_name[BLE_HID_ADV_NAME_MAX];
static uint8_t adv_name_len;

static int advertising_start(void);
static int rotate_adv_identity(void);
static void advertising_restart_work_handler(struct k_work *work);
K_WORK_DELAYABLE_DEFINE(advertising_restart_work, advertising_restart_work_handler);

static const uint8_t swift_pair_data[] = {
	0x06, 0x00, /* Microsoft Vendor ID */
	0x03,       /* Microsoft Beacon ID */
	0x00,       /* Pairing over Bluetooth LE only */
	0x80,       /* Reserved RSSI byte */
};

static const uint8_t uuid16_data[] = {
	BT_UUID_16_ENCODE(BT_UUID_HIDS_VAL),
	BT_UUID_16_ENCODE(BT_UUID_BAS_VAL),
};

#define SCAN_RSP_NAME_INDEX 0

static struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA(BT_DATA_UUID16_ALL, uuid16_data, sizeof(uuid16_data)),
	BT_DATA_BYTES(BT_DATA_GAP_APPEARANCE,
		      (CONFIG_BT_DEVICE_APPEARANCE >> 0) & 0xff,
		      (CONFIG_BT_DEVICE_APPEARANCE >> 8) & 0xff),
#if IS_ENABLED(CONFIG_KBD_BLE_HID_SWIFT_PAIR)
	BT_DATA(BT_DATA_MANUFACTURER_DATA, swift_pair_data, sizeof(swift_pair_data)),
#endif
};

static struct bt_data sd[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, adv_name, 0),
};

static const uint8_t report_map[] = {
	0x05, 0x01,       /* Usage Page (Generic Desktop) */
	0x09, 0x06,       /* Usage (Keyboard) */
	0xA1, 0x01,       /* Collection (Application) */
	0x85, HID_REPORT_ID_KEYBOARD,
	0x05, 0x07,       /* Usage Page (Keyboard/Keypad) */
	0x19, 0xe0,       /* Usage Minimum (Left Control) */
	0x29, 0xe7,       /* Usage Maximum (Right GUI) */
	0x15, 0x00,       /* Logical Minimum (0) */
	0x25, 0x01,       /* Logical Maximum (1) */
	0x75, 0x01,       /* Report Size (1) */
	0x95, 0x08,       /* Report Count (8) */
	0x81, 0x02,       /* Input (Data, Variable, Absolute) */
	0x95, 0x01,       /* Report Count (1) */
	0x75, 0x08,       /* Report Size (8) */
	0x81, 0x01,       /* Input (Constant) */
	0x95, 0x06,       /* Report Count (6) */
	0x75, 0x08,       /* Report Size (8) */
	0x15, 0x00,       /* Logical Minimum (0) */
	0x25, 0x65,       /* Logical Maximum (101) */
	0x05, 0x07,       /* Usage Page (Keyboard/Keypad) */
	0x19, 0x00,       /* Usage Minimum (0) */
	0x29, 0x65,       /* Usage Maximum (101) */
	0x81, 0x00,       /* Input (Data, Array) */
	0xC0,

	0x05, 0x0C,       /* Usage Page (Consumer) */
	0x09, 0x01,       /* Usage (Consumer Control) */
	0xA1, 0x01,       /* Collection (Application) */
	0x85, HID_REPORT_ID_CONSUMER,
	0x15, 0x00,       /* Logical Minimum (0) */
	0x26, 0xff, 0x03, /* Logical Maximum (0x03ff) */
	0x19, 0x00,       /* Usage Minimum (0) */
	0x2A, 0xff, 0x03, /* Usage Maximum (0x03ff) */
	0x75, 0x10,       /* Report Size (16) */
	0x95, 0x01,       /* Report Count (1) */
	0x81, 0x00,       /* Input (Data, Array, Absolute) */
	0xC0,
};

bool ble_hid_transport_ready(void)
{
	return atomic_test_bit(&ble_hid_state, BLE_HID_BT_READY) &&
	       current_conn != NULL;
}

static void prepare_adv_name(void)
{
	const char *name = CONFIG_BT_DEVICE_NAME;
	size_t full_len = strlen(name);

	adv_name_len = MIN(full_len, sizeof(adv_name));
	memcpy(adv_name, name, adv_name_len);
	sd[SCAN_RSP_NAME_INDEX].data_len = adv_name_len;
	sd[SCAN_RSP_NAME_INDEX].type = (adv_name_len == full_len) ?
				     BT_DATA_NAME_COMPLETE :
				     BT_DATA_NAME_SHORTENED;

	if (adv_name_len != full_len) {
		LOG_WRN("BLE advertising name shortened to %u bytes for Swift Pair",
			adv_name_len);
	}
}

static void select_adv_identity(void)
{
	bt_addr_le_t addrs[CONFIG_BT_ID_MAX];
	size_t id_count = ARRAY_SIZE(addrs);
	char addr_str[BT_ADDR_LE_STR_LEN];
	int id;

	if (!IS_ENABLED(CONFIG_KBD_BLE_HID_RANDOM_IDENTITY)) {
		return;
	}

	bt_id_get(addrs, &id_count);
	if (id_count > 1) {
		adv_id = 1;
		bt_addr_le_to_str(&addrs[adv_id], addr_str, sizeof(addr_str));
		LOG_INF("BLE HID advertising identity: id=%u addr=%s",
			adv_id, addr_str);
		return;
	}

	bt_addr_le_copy(&addrs[0], BT_ADDR_LE_ANY);
	id = bt_id_create(&addrs[0], NULL);
	if (id < 0) {
		LOG_WRN("BLE HID random identity create failed: %d", id);
		return;
	}

	adv_id = (uint8_t)id;
	bt_addr_le_to_str(&addrs[0], addr_str, sizeof(addr_str));
	LOG_INF("BLE HID generated advertising identity: id=%u addr=%s",
		adv_id, addr_str);
}

static int rotate_adv_identity(void)
{
	bt_addr_le_t addr;
	char addr_str[BT_ADDR_LE_STR_LEN];
	int err;

	if (!IS_ENABLED(CONFIG_KBD_BLE_HID_RANDOM_IDENTITY)) {
		return -ENOTSUP;
	}

	if (adv_id == BT_ID_DEFAULT) {
		return -EINVAL;
	}

	bt_addr_le_copy(&addr, BT_ADDR_LE_ANY);
	err = bt_id_reset(adv_id, &addr, NULL);
	if (err < 0) {
		return err;
	}

	bt_addr_le_to_str(&addr, addr_str, sizeof(addr_str));
	LOG_WRN("BLE HID rotated advertising identity after stale bond: id=%u addr=%s",
		adv_id, addr_str);

	return 0;
}

static int advertising_start(void)
{
	struct bt_le_adv_param adv_param = {
		.id = adv_id,
		.options = BT_LE_ADV_OPT_CONN,
		.interval_min = BT_GAP_ADV_FAST_INT_MIN_2,
		.interval_max = BT_GAP_ADV_FAST_INT_MAX_2,
		.peer = NULL,
	};
	int err;

	if (!atomic_test_bit(&ble_hid_state, BLE_HID_BT_READY)) {
		return -EAGAIN;
	}

	if (current_conn != NULL) {
		return 0;
	}

	if (atomic_test_bit(&ble_hid_state, BLE_HID_ADV_ACTIVE)) {
		return 0;
	}

	LOG_INF("BLE HID advertising start requested: gap_name=%s adv_name=%.*s swift_pair=%s",
		bt_get_name(), adv_name_len, adv_name,
		IS_ENABLED(CONFIG_KBD_BLE_HID_SWIFT_PAIR) ? "on" : "off");

	err = bt_le_adv_start(&adv_param, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
	if (err == -EALREADY) {
		atomic_set_bit(&ble_hid_state, BLE_HID_ADV_ACTIVE);
		return 0;
	}

	if (err) {
		LOG_ERR("BLE advertising start failed: %d", err);
		return err;
	}

	atomic_set_bit(&ble_hid_state, BLE_HID_ADV_ACTIVE);
	LOG_INF("BLE HID advertising started, name=%.*s",
		adv_name_len, adv_name);
	return 0;
}

static void advertising_restart_work_handler(struct k_work *work)
{
	int err;

	ARG_UNUSED(work);

	if (!atomic_test_bit(&ble_hid_state, BLE_HID_START_REQUESTED)) {
		return;
	}

	if (atomic_test_and_clear_bit(&ble_hid_state, BLE_HID_ROTATE_IDENTITY)) {
		err = rotate_adv_identity();
		if (err) {
			LOG_WRN("BLE HID identity rotation skipped: %d", err);
		}
	}

	(void)advertising_start();
}

static void advertising_restart_schedule(void)
{
	(void)k_work_reschedule(&advertising_restart_work,
				 K_MSEC(BLE_HID_ADV_RESTART_DELAY_MS));
}

int ble_hid_transport_start(void)
{
	LOG_INF("BLE HID transport start");
	atomic_set_bit(&ble_hid_state, BLE_HID_START_REQUESTED);
	return advertising_start();
}

int ble_hid_transport_stop(void)
{
	int err = 0;

	LOG_INF("BLE HID transport stop");
	atomic_clear_bit(&ble_hid_state, BLE_HID_START_REQUESTED);
	(void)k_work_cancel_delayable(&advertising_restart_work);
	k_msgq_purge(&ble_report_msgq);
	hid_report_builder_reset();

	if (atomic_test_and_clear_bit(&ble_hid_state, BLE_HID_ADV_ACTIVE)) {
		err = bt_le_adv_stop();
		if (err && err != -EALREADY) {
			LOG_WRN("BLE advertising stop failed: %d", err);
		}
	}

	if (current_conn != NULL) {
		err = bt_conn_disconnect(current_conn,
					 BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		if (err) {
			LOG_WRN("BLE disconnect failed: %d", err);
		}
	}

	return err;
}

static int enqueue_report(enum ble_hid_report_type type,
			  const uint8_t *report, uint8_t len)
{
	struct ble_hid_report_msg msg = {
		.type = type,
		.len = len,
	};

	if (!ble_hid_transport_ready()) {
		return -ENOTCONN;
	}

	if (len > sizeof(msg.data)) {
		return -EINVAL;
	}

	memcpy(msg.data, report, len);
	return k_msgq_put(&ble_report_msgq, &msg, K_NO_WAIT);
}

static int enqueue_consumer_usage(uint16_t usage)
{
	uint8_t report[HID_CONSUMER_REPORT_SIZE];
	int err;

	hid_report_builder_consumer(usage, report);
	err = enqueue_report(BLE_HID_REPORT_CONSUMER, &report[1],
			     HID_CONSUMER_REPORT_SIZE - 1);
	if (err) {
		return err;
	}

	hid_report_builder_consumer(0, report);
	return enqueue_report(BLE_HID_REPORT_CONSUMER, &report[1],
			      HID_CONSUMER_REPORT_SIZE - 1);
}

int ble_hid_transport_matrix_key(uint8_t row, uint8_t col, bool pressed)
{
	const struct hid_keymap_entry *entry = hid_keymap_lookup(row, col);

	if (entry == NULL) {
		return -ENOENT;
	}

	if (!ble_hid_transport_ready()) {
		if (!atomic_test_and_set_bit(&ble_hid_state, BLE_HID_WARN_NOT_READY)) {
			LOG_WRN("BLE keyboard input ignored: transport not ready");
		}
		return -ENOTCONN;
	}

	if (entry->report == HID_KEYMAP_REPORT_KEYBOARD) {
		uint8_t report[HID_KEYBOARD_REPORT_SIZE];
		int err = hid_report_builder_keyboard_update(entry->usage_id,
							     pressed, report);
		if (err) {
			LOG_WRN("BLE keyboard report update failed key=%s err=%d",
				hid_keymap_key_name(entry->key), err);
			return err;
		}

		return enqueue_report(BLE_HID_REPORT_KEYBOARD, &report[1],
				      HID_KEYBOARD_REPORT_SIZE - 1);
	}

	if (entry->report == HID_KEYMAP_REPORT_CONSUMER) {
		if (!pressed) {
			return 0;
		}

		return enqueue_consumer_usage(entry->usage_id);
	}

	return -ENOTSUP;
}

int ble_hid_transport_encoder(bool clockwise)
{
	const struct hid_keymap_entry *entry = hid_keymap_lookup_encoder(clockwise);

	if (!ble_hid_transport_ready()) {
		if (!atomic_test_and_set_bit(&ble_hid_state, BLE_HID_WARN_NOT_READY)) {
			LOG_WRN("BLE encoder input ignored: transport not ready");
		}
		return -ENOTCONN;
	}

	if (entry->report != HID_KEYMAP_REPORT_CONSUMER) {
		return -ENOTSUP;
	}

	return enqueue_consumer_usage(entry->usage_id);
}

int ble_hid_transport_release_all(void)
{
	uint8_t keyboard_report[HID_KEYBOARD_REPORT_SIZE - 1] = { 0 };
	uint8_t consumer_report[HID_CONSUMER_REPORT_SIZE];
	int err;

	hid_report_builder_consumer(0, consumer_report);
	hid_report_builder_reset();

	if (!ble_hid_transport_ready()) {
		return -ENOTCONN;
	}

	err = enqueue_report(BLE_HID_REPORT_KEYBOARD, keyboard_report,
			     sizeof(keyboard_report));
	if (err) {
		return err;
	}

	return enqueue_report(BLE_HID_REPORT_CONSUMER, &consumer_report[1],
			      HID_CONSUMER_REPORT_SIZE - 1);
}

static void notif_complete(struct bt_conn *conn, void *user_data)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(user_data);

	k_sem_give(&ble_report_done_sem);
}

static int send_keyboard_report(const struct ble_hid_report_msg *msg)
{
	if (atomic_test_bit(&ble_hid_state, BLE_HID_BOOT_MODE)) {
		if (!atomic_test_bit(&ble_hid_state, BLE_HID_BOOT_KEYBOARD_NOTIFY)) {
			if (!atomic_test_and_set_bit(&ble_hid_state,
						     BLE_HID_WARN_KEYBOARD_NOTIFY)) {
				LOG_WRN("BLE keyboard report blocked: boot notifications not enabled");
			}
			return -EACCES;
		}

		return bt_hids_boot_kb_inp_rep_send(&hids_obj, current_conn,
						    msg->data, msg->len,
						    notif_complete);
	}

	if (!atomic_test_bit(&ble_hid_state, BLE_HID_KEYBOARD_NOTIFY)) {
		if (!atomic_test_and_set_bit(&ble_hid_state,
					     BLE_HID_WARN_KEYBOARD_NOTIFY)) {
			LOG_WRN("BLE keyboard report blocked: notifications not enabled");
		}
		return -EACCES;
	}

	return bt_hids_inp_rep_send(&hids_obj, current_conn, 0,
				    msg->data, msg->len, notif_complete);
}

static int send_consumer_report(const struct ble_hid_report_msg *msg)
{
	if (!atomic_test_bit(&ble_hid_state, BLE_HID_CONSUMER_NOTIFY)) {
		if (!atomic_test_and_set_bit(&ble_hid_state,
					     BLE_HID_WARN_CONSUMER_NOTIFY)) {
			LOG_WRN("BLE consumer report blocked: notifications not enabled");
		}
		return -EACCES;
	}

	return bt_hids_inp_rep_send(&hids_obj, current_conn, 1,
				    msg->data, msg->len, notif_complete);
}

static void ble_hid_thread(void)
{
	while (true) {
		struct ble_hid_report_msg msg;
		int err;

		k_msgq_get(&ble_report_msgq, &msg, K_FOREVER);

		if (!ble_hid_transport_ready()) {
			continue;
		}

		err = k_sem_take(&ble_report_done_sem, K_MSEC(300));
		if (err) {
			LOG_WRN("Previous BLE HID report did not complete: %d", err);
			k_sem_reset(&ble_report_done_sem);
			k_sem_give(&ble_report_done_sem);
		}

		if (msg.type == BLE_HID_REPORT_KEYBOARD) {
			err = send_keyboard_report(&msg);
		} else {
			err = send_consumer_report(&msg);
		}

		if (err) {
			if (err != -EACCES) {
				LOG_WRN("BLE HID report send failed: %d", err);
			}
			k_sem_give(&ble_report_done_sem);
		}
	}
}

K_THREAD_DEFINE(ble_hid_tid, BLE_HID_THREAD_STACK_SIZE, ble_hid_thread,
		NULL, NULL, NULL, BLE_HID_THREAD_PRIORITY, 0, 0);

static void input_notify_handler(uint8_t report_id, enum bt_hids_notify_evt evt)
{
	bool enabled = (evt == BT_HIDS_CCCD_EVT_NOTIFY_ENABLED);

	if (report_id == HID_REPORT_ID_KEYBOARD) {
		atomic_set_bit_to(&ble_hid_state, BLE_HID_KEYBOARD_NOTIFY, enabled);
		if (enabled) {
			atomic_clear_bit(&ble_hid_state, BLE_HID_WARN_KEYBOARD_NOTIFY);
		}
		LOG_INF("BLE keyboard notifications %s", enabled ? "enabled" : "disabled");
	} else if (report_id == HID_REPORT_ID_CONSUMER) {
		atomic_set_bit_to(&ble_hid_state, BLE_HID_CONSUMER_NOTIFY, enabled);
		if (enabled) {
			atomic_clear_bit(&ble_hid_state, BLE_HID_WARN_CONSUMER_NOTIFY);
		}
		LOG_INF("BLE consumer notifications %s", enabled ? "enabled" : "disabled");
	}
}

static void boot_keyboard_notify_handler(enum bt_hids_notify_evt evt)
{
	bool enabled = (evt == BT_HIDS_CCCD_EVT_NOTIFY_ENABLED);

	atomic_set_bit_to(&ble_hid_state, BLE_HID_BOOT_KEYBOARD_NOTIFY, enabled);
	if (enabled) {
		atomic_clear_bit(&ble_hid_state, BLE_HID_WARN_KEYBOARD_NOTIFY);
	}
	LOG_INF("BLE boot keyboard notifications %s", enabled ? "enabled" : "disabled");
}

static void boot_keyboard_output_handler(struct bt_hids_rep *rep,
					 struct bt_conn *conn, bool write)
{
	ARG_UNUSED(rep);
	ARG_UNUSED(conn);
	ARG_UNUSED(write);
}

static void pm_evt_handler(enum bt_hids_pm_evt evt, struct bt_conn *conn)
{
	ARG_UNUSED(conn);

	if (evt == BT_HIDS_PM_EVT_BOOT_MODE_ENTERED) {
		atomic_set_bit(&ble_hid_state, BLE_HID_BOOT_MODE);
		LOG_INF("BLE HID boot protocol mode");
	} else if (evt == BT_HIDS_PM_EVT_REPORT_MODE_ENTERED) {
		atomic_clear_bit(&ble_hid_state, BLE_HID_BOOT_MODE);
		LOG_INF("BLE HID report protocol mode");
	}
}

static void cp_evt_handler(enum bt_hids_cp_evt evt)
{
	LOG_INF("BLE HID control point: %s",
		evt == BT_HIDS_CP_EVT_HOST_SUSP ? "suspend" : "exit suspend");
}

static int hids_init(void)
{
	struct bt_hids_init_param init = { 0 };
	struct bt_hids_inp_rep *rep;

	init.rep_map.data = report_map;
	init.rep_map.size = sizeof(report_map);
	init.info.bcd_hid = BASE_USB_HID_SPEC_VERSION;
	init.info.b_country_code = 0;
	init.info.flags = BT_HIDS_REMOTE_WAKE | BT_HIDS_NORMALLY_CONNECTABLE;
	init.is_kb = true;
	init.pm_evt_handler = pm_evt_handler;
	init.cp_evt_handler = cp_evt_handler;
	init.boot_kb_notif_handler = boot_keyboard_notify_handler;
	init.boot_kb_outp_rep_handler = boot_keyboard_output_handler;

	rep = &init.inp_rep_group_init.reports[0];
	rep->id = HID_REPORT_ID_KEYBOARD;
	rep->size = HID_KEYBOARD_REPORT_SIZE - 1;
	rep->handler_ext = input_notify_handler;
	init.inp_rep_group_init.cnt++;

	rep = &init.inp_rep_group_init.reports[1];
	rep->id = HID_REPORT_ID_CONSUMER;
	rep->size = HID_CONSUMER_REPORT_SIZE - 1;
	rep->handler_ext = input_notify_handler;
	init.inp_rep_group_init.cnt++;

	return bt_hids_init(&hids_obj, &init);
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	char addr[BT_ADDR_LE_STR_LEN];

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));

	if (err) {
		LOG_WRN("BLE connection failed: %s err=0x%02x %s",
			addr, err, bt_hci_err_to_str(err));
		return;
	}

	current_conn = bt_conn_ref(conn);
	(void)k_work_cancel_delayable(&advertising_restart_work);
	atomic_clear_bit(&ble_hid_state, BLE_HID_ADV_ACTIVE);
	atomic_clear_bit(&ble_hid_state, BLE_HID_BOOT_MODE);
	atomic_clear_bit(&ble_hid_state, BLE_HID_WARN_NOT_READY);
	atomic_clear_bit(&ble_hid_state, BLE_HID_WARN_KEYBOARD_NOTIFY);
	atomic_clear_bit(&ble_hid_state, BLE_HID_WARN_CONSUMER_NOTIFY);

	err = bt_hids_connected(&hids_obj, conn);
	if (err) {
		LOG_ERR("Failed to bind HIDS connection: %d", err);
	}

	err = bt_conn_set_security(conn, BT_SECURITY_L2);
	if (err) {
		LOG_WRN("Failed to request BLE security: %d", err);
	}

	LOG_INF("BLE connected: %s", addr);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	char addr[BT_ADDR_LE_STR_LEN];
	int err;

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	LOG_INF("BLE disconnected: %s reason=0x%02x %s",
		addr, reason, bt_hci_err_to_str(reason));

	err = bt_hids_disconnected(&hids_obj, conn);
	if (err) {
		LOG_WRN("Failed to unbind HIDS connection: %d", err);
	}

	if (current_conn == conn) {
		bt_conn_unref(current_conn);
		current_conn = NULL;
	}

	atomic_clear_bit(&ble_hid_state, BLE_HID_KEYBOARD_NOTIFY);
	atomic_clear_bit(&ble_hid_state, BLE_HID_CONSUMER_NOTIFY);
	atomic_clear_bit(&ble_hid_state, BLE_HID_BOOT_KEYBOARD_NOTIFY);
	atomic_clear_bit(&ble_hid_state, BLE_HID_BOOT_MODE);
	atomic_clear_bit(&ble_hid_state, BLE_HID_WARN_NOT_READY);
	atomic_clear_bit(&ble_hid_state, BLE_HID_WARN_KEYBOARD_NOTIFY);
	atomic_clear_bit(&ble_hid_state, BLE_HID_WARN_CONSUMER_NOTIFY);
	k_msgq_purge(&ble_report_msgq);
	hid_report_builder_reset();

	if (atomic_test_bit(&ble_hid_state, BLE_HID_START_REQUESTED)) {
		advertising_restart_schedule();
	}
}

static void security_changed(struct bt_conn *conn, bt_security_t level,
			     enum bt_security_err err)
{
	char addr[BT_ADDR_LE_STR_LEN];
	int cleanup_err;

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));

	if (err) {
		LOG_WRN("BLE security failed: %s level=%u err=%s",
			addr, level, bt_security_err_to_str(err));

		cleanup_err = bt_unpair(adv_id, bt_conn_get_dst(conn));
		if (cleanup_err && cleanup_err != -ENOENT) {
			LOG_WRN("BLE bond cleanup failed for id=%u: %d",
				adv_id, cleanup_err);
		} else {
			LOG_WRN("BLE bond cleanup requested for id=%u peer=%s",
				adv_id, addr);
		}

		if (adv_id != BT_ID_DEFAULT) {
			cleanup_err = bt_unpair(BT_ID_DEFAULT, bt_conn_get_dst(conn));
			if (cleanup_err && cleanup_err != -ENOENT) {
				LOG_WRN("BLE default-id bond cleanup failed: %d",
					cleanup_err);
			}
		}

		if (err == BT_SECURITY_ERR_PIN_OR_KEY_MISSING ||
		    err == BT_SECURITY_ERR_UNSPECIFIED) {
			atomic_set_bit(&ble_hid_state, BLE_HID_ROTATE_IDENTITY);
		}

		cleanup_err = bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);
		if (cleanup_err && cleanup_err != -ENOTCONN) {
			LOG_WRN("BLE security failure disconnect failed: %d", cleanup_err);
		}

		LOG_WRN("Remove MiniKBD/unknown cached device on the host and pair again");
		return;
	}

	LOG_INF("BLE security changed: %s level=%u", addr, level);
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
};

#if IS_ENABLED(CONFIG_BT_SMP_APP_PAIRING_ACCEPT)
static enum bt_security_err pairing_accept(struct bt_conn *conn,
					   const struct bt_conn_pairing_feat *const feat)
{
	char addr[BT_ADDR_LE_STR_LEN];

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));

	if (feat != NULL) {
		LOG_INF("BLE pairing accept: %s io_cap=0x%02x auth=0x%02x key_size=%u",
			addr, feat->io_capability, feat->auth_req,
			feat->max_enc_key_size);
	} else {
		LOG_INF("BLE pairing accept: %s", addr);
	}

	return BT_SECURITY_ERR_SUCCESS;
}
#endif

static void pairing_confirm(struct bt_conn *conn)
{
	char addr[BT_ADDR_LE_STR_LEN];
	int err;

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	LOG_INF("BLE pairing confirm: %s", addr);

	err = bt_conn_auth_pairing_confirm(conn);
	if (err) {
		LOG_WRN("BLE pairing confirm failed: %d", err);
	}
}

static void auth_cancel(struct bt_conn *conn)
{
	char addr[BT_ADDR_LE_STR_LEN];

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	LOG_WRN("BLE authentication cancelled: %s", addr);
}

static const struct bt_conn_auth_cb auth_cb = {
#if IS_ENABLED(CONFIG_BT_SMP_APP_PAIRING_ACCEPT)
	.pairing_accept = pairing_accept,
#endif
	.pairing_confirm = pairing_confirm,
	.cancel = auth_cancel,
};

static void pairing_complete(struct bt_conn *conn, bool bonded)
{
	char addr[BT_ADDR_LE_STR_LEN];

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	LOG_INF("BLE pairing completed: %s bonded=%d", addr, bonded);
}

static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
	char addr[BT_ADDR_LE_STR_LEN];

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	LOG_WRN("BLE pairing failed: %s reason=%s",
		addr, bt_security_err_to_str(reason));
}

static struct bt_conn_auth_info_cb auth_info_cb = {
	.pairing_complete = pairing_complete,
	.pairing_failed = pairing_failed,
};

static void bt_ready(int err)
{
	if (err) {
		LOG_ERR("Bluetooth init failed: %d", err);
		return;
	}

	atomic_set_bit(&ble_hid_state, BLE_HID_BT_READY);
	LOG_INF("Bluetooth initialized: gap_name=%s appearance=%u",
		bt_get_name(), CONFIG_BT_DEVICE_APPEARANCE);

	if (IS_ENABLED(CONFIG_SETTINGS)) {
		err = settings_load();
		if (err) {
			LOG_WRN("Settings load failed: %d", err);
		}
	}

	select_adv_identity();

	if (IS_ENABLED(CONFIG_BT_BAS) && IS_ENABLED(CONFIG_KBD_BATTERY_MONITOR)) {
		int level = battery_get_level_percent();

		if (level >= 0) {
			bt_bas_set_battery_level((uint8_t)level);
		}
	}

	if (atomic_test_bit(&ble_hid_state, BLE_HID_START_REQUESTED)) {
		(void)advertising_start();
	}
}

static int ble_hid_transport_init(void)
{
	int err;

	prepare_adv_name();

	err = hids_init();
	if (err) {
		LOG_ERR("HIDS init failed: %d", err);
		return err;
	}

	err = bt_conn_auth_cb_register(&auth_cb);
	if (err) {
		LOG_ERR("BLE auth callback register failed: %d", err);
		return err;
	}

	err = bt_conn_auth_info_cb_register(&auth_info_cb);
	if (err) {
		LOG_ERR("BLE auth info callback register failed: %d", err);
		return err;
	}

	err = bt_enable(bt_ready);
	if (err) {
		LOG_ERR("Bluetooth enable failed: %d", err);
		return err;
	}

	LOG_INF("BLE HID transport initialized");
	return 0;
}

SYS_INIT(ble_hid_transport_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
