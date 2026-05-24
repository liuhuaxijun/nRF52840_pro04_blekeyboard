#include <stddef.h>
#include <stdint.h>

#include <zephyr/init.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include "hid_keymap.h"

/* 产品静态键位表：矩阵坐标/旋钮方向映射到 HID usage。 */
LOG_MODULE_REGISTER(hid_keymap, LOG_LEVEL_INF);

#define HID_USAGE_PAGE_KEYBOARD 0x07
#define HID_USAGE_PAGE_CONSUMER 0x0c

#define HID_USAGE_CONSUMER_MUTE 0x00e2
#define HID_USAGE_CONSUMER_VOLUME_INCREMENT 0x00e9
#define HID_USAGE_CONSUMER_VOLUME_DECREMENT 0x00ea

static const struct hid_keymap_entry matrix_keymap[] = {
	/* 旋钮按压开关接入矩阵坐标 [0,3]。 */
	{ 0, 3, KBD_KEY_MUTE, HID_KEYMAP_REPORT_CONSUMER,
	  HID_USAGE_PAGE_CONSUMER, HID_USAGE_CONSUMER_MUTE, "mute", "mute" },

	{ 1, 0, KBD_KEY_KP_NUMLOCK, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x53, "numlock", "numlock" },
	{ 1, 1, KBD_KEY_KP_SLASH, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x54, "/", "kp/" },
	{ 1, 2, KBD_KEY_KP_ASTERISK, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x55, "*", "kp*" },
	{ 1, 3, KBD_KEY_KP_MINUS, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x56, "-", "kp-" },

	{ 2, 0, KBD_KEY_KP_7, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x5f, "7", "kp7" },
	{ 2, 1, KBD_KEY_KP_8, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x60, "8", "kp8" },
	{ 2, 2, KBD_KEY_KP_9, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x61, "9", "kp9" },

	{ 3, 0, KBD_KEY_KP_4, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x5c, "4", "kp4" },
	{ 3, 1, KBD_KEY_KP_5, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x5d, "5", "kp5" },
	{ 3, 2, KBD_KEY_KP_6, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x5e, "6", "kp6" },
	{ 3, 3, KBD_KEY_KP_PLUS, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x57, "+", "kp+" },

	{ 4, 0, KBD_KEY_KP_1, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x59, "1", "kp1" },
	{ 4, 1, KBD_KEY_KP_2, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x5a, "2", "kp2" },
	{ 4, 2, KBD_KEY_KP_3, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x5b, "3", "kp3" },

	{ 5, 0, KBD_KEY_KP_0, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x62, "0", "kp0" },
	{ 5, 1, KBD_KEY_KP_DOT, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x63, ".", "kp." },
	{ 5, 3, KBD_KEY_KP_ENTER, HID_KEYMAP_REPORT_KEYBOARD, HID_USAGE_PAGE_KEYBOARD, 0x58, "enter", "kpenter" },
};

static const struct hid_keymap_entry encoder_cw = {
	0, 3, KBD_KEY_VOL_UP, HID_KEYMAP_REPORT_CONSUMER,
	HID_USAGE_PAGE_CONSUMER, HID_USAGE_CONSUMER_VOLUME_INCREMENT,
	"volume_up", "vol+"
};

static const struct hid_keymap_entry encoder_ccw = {
	0, 3, KBD_KEY_VOL_DOWN, HID_KEYMAP_REPORT_CONSUMER,
	HID_USAGE_PAGE_CONSUMER, HID_USAGE_CONSUMER_VOLUME_DECREMENT,
	"volume_down", "vol-"
};

const struct hid_keymap_entry *hid_keymap_lookup(uint8_t row, uint8_t col)
{
	for (size_t i = 0; i < ARRAY_SIZE(matrix_keymap); i++) {
		if (matrix_keymap[i].row == row && matrix_keymap[i].col == col) {
			return &matrix_keymap[i];
		}
	}

	return NULL;
}

const struct hid_keymap_entry *hid_keymap_lookup_encoder(bool clockwise)
{
	return clockwise ? &encoder_cw : &encoder_ccw;
}

const char *hid_keymap_report_name(enum hid_keymap_report report)
{
	switch (report) {
	case HID_KEYMAP_REPORT_KEYBOARD:
		return "keyboard";
	case HID_KEYMAP_REPORT_CONSUMER:
		return "consumer";
	default:
		return "unknown";
	}
}

const char *hid_keymap_key_name(enum hid_keymap_key key)
{
	switch (key) {
	case KBD_KEY_MUTE:
		return "KBD_KEY_MUTE";
	case KBD_KEY_KP_NUMLOCK:
		return "KBD_KEY_KP_NUMLOCK";
	case KBD_KEY_KP_SLASH:
		return "KBD_KEY_KP_SLASH";
	case KBD_KEY_KP_ASTERISK:
		return "KBD_KEY_KP_ASTERISK";
	case KBD_KEY_KP_MINUS:
		return "KBD_KEY_KP_MINUS";
	case KBD_KEY_KP_7:
		return "KBD_KEY_KP_7";
	case KBD_KEY_KP_8:
		return "KBD_KEY_KP_8";
	case KBD_KEY_KP_9:
		return "KBD_KEY_KP_9";
	case KBD_KEY_KP_4:
		return "KBD_KEY_KP_4";
	case KBD_KEY_KP_5:
		return "KBD_KEY_KP_5";
	case KBD_KEY_KP_6:
		return "KBD_KEY_KP_6";
	case KBD_KEY_KP_PLUS:
		return "KBD_KEY_KP_PLUS";
	case KBD_KEY_KP_1:
		return "KBD_KEY_KP_1";
	case KBD_KEY_KP_2:
		return "KBD_KEY_KP_2";
	case KBD_KEY_KP_3:
		return "KBD_KEY_KP_3";
	case KBD_KEY_KP_0:
		return "KBD_KEY_KP_0";
	case KBD_KEY_KP_DOT:
		return "KBD_KEY_KP_DOT";
	case KBD_KEY_KP_ENTER:
		return "KBD_KEY_KP_ENTER";
	case KBD_KEY_VOL_UP:
		return "KBD_KEY_VOL_UP";
	case KBD_KEY_VOL_DOWN:
		return "KBD_KEY_VOL_DOWN";
	case KBD_KEY_NONE:
	default:
		return "KBD_KEY_NONE";
	}
}

static void log_entry(const char *prefix, const struct hid_keymap_entry *entry)
{
	if (entry->report == HID_KEYMAP_REPORT_KEYBOARD) {
		LOG_INF("%s value=%s usage=0x%02x (%s) key=%s report=%s page=0x%02x",
			prefix, entry->value, entry->usage_id, entry->usage_name,
			hid_keymap_key_name(entry->key),
			hid_keymap_report_name(entry->report),
			entry->usage_page);
	} else {
		LOG_INF("%s value=%s usage=0x%04x (%s) key=%s report=%s page=0x%02x",
			prefix, entry->value, entry->usage_id, entry->usage_name,
			hid_keymap_key_name(entry->key),
			hid_keymap_report_name(entry->report),
			entry->usage_page);
	}
}

void hid_keymap_log_key_press(uint8_t row, uint8_t col)
{
	const struct hid_keymap_entry *entry = hid_keymap_lookup(row, col);

	if (entry == NULL) {
		LOG_WRN("hid_keymap: unmapped coord=[%u,%u]", row, col);
		return;
	}

	if (entry->report == HID_KEYMAP_REPORT_KEYBOARD) {
		LOG_INF("hid_keymap: key[%u.%u] value=%s usage=0x%02x (%s) key=%s report=%s page=0x%02x",
			row, col, entry->value, entry->usage_id, entry->usage_name,
			hid_keymap_key_name(entry->key),
			hid_keymap_report_name(entry->report),
			entry->usage_page);
	} else {
		LOG_INF("hid_keymap: key[%u.%u] value=%s usage=0x%04x (%s) key=%s report=%s page=0x%02x",
			row, col, entry->value, entry->usage_id, entry->usage_name,
			hid_keymap_key_name(entry->key),
			hid_keymap_report_name(entry->report),
			entry->usage_page);
	}
}

void hid_keymap_log_encoder(bool clockwise)
{
	const struct hid_keymap_entry *entry = hid_keymap_lookup_encoder(clockwise);

	if (entry->report == HID_KEYMAP_REPORT_KEYBOARD) {
		LOG_INF("hid_keymap: encoder dir=%s value=%s usage=0x%02x (%s) key=%s report=%s page=0x%02x",
			clockwise ? "cw" : "ccw",
			entry->value, entry->usage_id, entry->usage_name,
			hid_keymap_key_name(entry->key),
			hid_keymap_report_name(entry->report),
			entry->usage_page);
	} else {
		LOG_INF("hid_keymap: encoder dir=%s value=%s usage=0x%04x (%s) key=%s report=%s page=0x%02x",
			clockwise ? "cw" : "ccw",
			entry->value, entry->usage_id, entry->usage_name,
			hid_keymap_key_name(entry->key),
			hid_keymap_report_name(entry->report),
			entry->usage_page);
	}
}

static int hid_keymap_init(void)
{
	if (!IS_ENABLED(CONFIG_KBD_HID_KEYMAP_DEBUG_LOG)) {
		return 0;
	}

	for (size_t i = 0; i < ARRAY_SIZE(matrix_keymap); i++) {
		char prefix[32];

		snprintk(prefix, sizeof(prefix), "hid_keymap: [%u,%u] ->",
			 matrix_keymap[i].row, matrix_keymap[i].col);
		log_entry(prefix, &matrix_keymap[i]);
	}

	log_entry("hid_keymap: encoder cw ->", &encoder_cw);
	log_entry("hid_keymap: encoder ccw ->", &encoder_ccw);

	return 0;
}

SYS_INIT(hid_keymap_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
