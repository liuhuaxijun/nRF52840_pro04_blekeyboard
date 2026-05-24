#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include "hid_report_builder.h"

/* 维护当前键盘状态，并序列化 Keyboard/Consumer HID report。 */
static uint8_t keyboard_usages[HID_KEYBOARD_MAX_KEYS];

void hid_report_builder_reset(void)
{
	/* USB 断开或 HID interface 不 ready 时，清空所有“仍按下”的按键状态。 */
	memset(keyboard_usages, 0, sizeof(keyboard_usages));
}

static int find_usage(uint8_t usage)
{
	/* 查找某个 usage 当前是否已经在 6 键槽里。 */
	for (size_t i = 0; i < ARRAY_SIZE(keyboard_usages); i++) {
		if (keyboard_usages[i] == usage) {
			return (int)i;
		}
	}

	return -ENOENT;
}

static int find_empty_slot(void)
{
	/* Keyboard report 最多同时携带 6 个普通键 usage。 */
	for (size_t i = 0; i < ARRAY_SIZE(keyboard_usages); i++) {
		if (keyboard_usages[i] == 0) {
			return (int)i;
		}
	}

	return -ENOSPC;
}

static void fill_keyboard_report(uint8_t report[HID_KEYBOARD_REPORT_SIZE])
{
	/* Report ID + 修饰键 + 保留字节 + 6 键无冲 usage 槽。 */
	report[0] = HID_REPORT_ID_KEYBOARD;
	report[1] = 0;
	report[2] = 0;
	memcpy(&report[3], keyboard_usages, sizeof(keyboard_usages));
}

int hid_report_builder_keyboard_update(uint16_t usage, bool pressed,
				       uint8_t report[HID_KEYBOARD_REPORT_SIZE])
{
	if (usage == 0 || usage > UINT8_MAX) {
		return -EINVAL;
	}

	/* Keyboard page 的 usage 在本 report 中按 8 bit 存放。 */
	uint8_t usage8 = (uint8_t)usage;
	int idx = find_usage(usage8);

	if (pressed) {
		/* 按下：如果还没记录，就找一个空槽加入当前按下集合。 */
		if (idx < 0) {
			idx = find_empty_slot();
			if (idx < 0) {
				return idx;
			}

			keyboard_usages[idx] = usage8;
		}
	} else if (idx >= 0) {
		/* 释放：如果这个键在当前按下集合中，就清掉对应槽位。 */
		keyboard_usages[idx] = 0;
	}

	fill_keyboard_report(report);
	return 0;
}

void hid_report_builder_consumer(uint16_t usage,
				 uint8_t report[HID_CONSUMER_REPORT_SIZE])
{
	/* Consumer Control report 携带一个 16-bit usage，小端序。 */
	report[0] = HID_REPORT_ID_CONSUMER;
	report[1] = (uint8_t)(usage & 0xff);
	report[2] = (uint8_t)(usage >> 8);
}
