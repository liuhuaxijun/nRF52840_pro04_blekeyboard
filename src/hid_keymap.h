#ifndef HID_KEYMAP_H_
#define HID_KEYMAP_H_

#include <stdbool.h>
#include <stdint.h>

/* 每个键位选择要生成的 HID report 类型。 */
enum hid_keymap_report {
	HID_KEYMAP_REPORT_KEYBOARD,
	HID_KEYMAP_REPORT_CONSUMER,
};

enum hid_keymap_key {
	KBD_KEY_NONE = 0,
	KBD_KEY_MUTE,
	KBD_KEY_KP_NUMLOCK,
	KBD_KEY_KP_SLASH,
	KBD_KEY_KP_ASTERISK,
	KBD_KEY_KP_MINUS,
	KBD_KEY_KP_7,
	KBD_KEY_KP_8,
	KBD_KEY_KP_9,
	KBD_KEY_KP_4,
	KBD_KEY_KP_5,
	KBD_KEY_KP_6,
	KBD_KEY_KP_PLUS,
	KBD_KEY_KP_1,
	KBD_KEY_KP_2,
	KBD_KEY_KP_3,
	KBD_KEY_KP_0,
	KBD_KEY_KP_DOT,
	KBD_KEY_KP_ENTER,
	KBD_KEY_VOL_UP,
	KBD_KEY_VOL_DOWN,
};

struct hid_keymap_entry {
	/* 矩阵坐标；旋钮旋转使用独立查询入口。 */
	uint8_t row;
	uint8_t col;
	enum hid_keymap_key key;
	enum hid_keymap_report report;
	uint16_t usage_page;
	uint16_t usage_id;
	const char *value;
	const char *usage_name;
};

const struct hid_keymap_entry *hid_keymap_lookup(uint8_t row, uint8_t col);
const struct hid_keymap_entry *hid_keymap_lookup_encoder(bool clockwise);

const char *hid_keymap_key_name(enum hid_keymap_key key);
const char *hid_keymap_report_name(enum hid_keymap_report report);

void hid_keymap_log_key_press(uint8_t row, uint8_t col);
void hid_keymap_log_encoder(bool clockwise);

#endif /* HID_KEYMAP_H_ */
