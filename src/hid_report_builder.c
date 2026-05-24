#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include "hid_report_builder.h"

/*
 * 这个数组就是“当前仍然处于按下状态的普通键集合”。
 *
 * HID boot keyboard report 不是每次只发一个键，而是每帧发：
 *   当前最多 6 个还按着的键
 *
 * 例如同时按下 7 和 8，这里可能保存：
 *   keyboard_usages[0] = 0x5f  // keypad 7
 *   keyboard_usages[1] = 0x60  // keypad 8
 */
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
	/*
	 * 注意这里的 report[0] 是 Report ID。
	 * 所以真正的 boot keyboard 8 字节内容向后偏移了一位：
	 *   report[1] modifier
	 *   report[2] reserved
	 *   report[3..8] key usages
	 */
	report[0] = HID_REPORT_ID_KEYBOARD;
	report[1] = 0;
	report[2] = 0;
	memcpy(&report[3], keyboard_usages, sizeof(keyboard_usages));
}

int hid_report_builder_keyboard_update(uint16_t usage, bool pressed,
				       uint8_t report[HID_KEYBOARD_REPORT_SIZE])
{
	/*
	 * 本项目第一版只处理普通 Keyboard Page usage。
	 * Keyboard report 的普通键 usage 用 1 字节表示，因此不能超过 0xff。
	 */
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
				/* 6 个槽都满了，无法再塞入第 7 个普通键。 */
				return idx;
			}

			keyboard_usages[idx] = usage8;
		}
	} else if (idx >= 0) {
		/* 释放：如果这个键在当前按下集合中，就清掉对应槽位。 */
		keyboard_usages[idx] = 0;
	}

	/* 无论按下还是释放，最后都根据当前状态重新生成一整帧 report。 */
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
