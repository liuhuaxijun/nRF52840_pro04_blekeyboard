#ifndef HID_REPORT_BUILDER_H_
#define HID_REPORT_BUILDER_H_

#include <stdbool.h>
#include <stdint.h>

/* HID report ID：主机用它区分同一个 HID 设备里的不同 report。 */
#define HID_REPORT_ID_KEYBOARD 1
#define HID_REPORT_ID_CONSUMER 2

/*
 * Keyboard report:
 *   byte0: Report ID
 *   byte1: modifier，例如 Ctrl/Shift/Alt，本项目第一版不用
 *   byte2: reserved，HID 标准保留字节
 *   byte3~byte8: 最多 6 个普通按键 usage
 */
#define HID_KEYBOARD_REPORT_SIZE 9

/*
 * Consumer report:
 *   byte0: Report ID
 *   byte1~byte2: 一个 16-bit Consumer usage，小端序
 */
#define HID_CONSUMER_REPORT_SIZE 3

/* 标准 boot keyboard report 最多同时上报 6 个普通按键。 */
#define HID_KEYBOARD_MAX_KEYS 6

/*
 * HID report 构造器。
 *
 * 这里只负责把“按键 usage 状态”变成 HID report 字节数组；
 * 不关心 report 最终通过 USB、BLE 还是其他 transport 发送。
 */
void hid_report_builder_reset(void);

/*
 * 更新普通键盘按键状态，并输出一帧新的 keyboard report。
 *
 * usage:   HID Keyboard Page 里的 usage id，例如小键盘 7 是 0x5f
 * pressed: true 表示按下，false 表示释放
 * report:  输出缓冲区，由调用方传入 9 字节数组
 */
int hid_report_builder_keyboard_update(uint16_t usage, bool pressed,
				       uint8_t report[HID_KEYBOARD_REPORT_SIZE]);

/*
 * 生成 Consumer Control report。
 *
 * usage 为 0 表示释放；非 0 表示按下某个 Consumer usage，
 * 例如静音 0x00e2、音量加 0x00e9、音量减 0x00ea。
 */
void hid_report_builder_consumer(uint16_t usage,
				 uint8_t report[HID_CONSUMER_REPORT_SIZE]);

#endif /* HID_REPORT_BUILDER_H_ */
