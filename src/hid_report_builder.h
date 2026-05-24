#ifndef HID_REPORT_BUILDER_H_
#define HID_REPORT_BUILDER_H_

#include <stdbool.h>
#include <stdint.h>

#define HID_REPORT_ID_KEYBOARD 1
#define HID_REPORT_ID_CONSUMER 2

#define HID_KEYBOARD_REPORT_SIZE 9
#define HID_CONSUMER_REPORT_SIZE 3
#define HID_KEYBOARD_MAX_KEYS 6

/*
 * HID report 构造器。
 *
 * 这里只负责把“按键 usage 状态”变成 HID report 字节数组；
 * 不关心 report 最终通过 USB、BLE 还是其他 transport 发送。
 */
void hid_report_builder_reset(void);
int hid_report_builder_keyboard_update(uint16_t usage, bool pressed,
				       uint8_t report[HID_KEYBOARD_REPORT_SIZE]);
void hid_report_builder_consumer(uint16_t usage,
				 uint8_t report[HID_CONSUMER_REPORT_SIZE]);

#endif /* HID_REPORT_BUILDER_H_ */
