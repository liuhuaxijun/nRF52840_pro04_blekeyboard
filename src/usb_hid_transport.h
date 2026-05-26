#ifndef USB_HID_TRANSPORT_H_
#define USB_HID_TRANSPORT_H_

#include <stdbool.h>
#include <stdint.h>

/*
 * USB HID 传输接口。
 *
 * matrix_key() 接收矩阵坐标和按下/释放状态；
 * encoder() 接收旋钮方向，并生成音量加/减 Consumer report。
 */
bool usb_hid_transport_ready(void);
bool usb_hid_transport_vbus_present(void);
int usb_hid_transport_release_all(void);
int usb_hid_transport_matrix_key(uint8_t row, uint8_t col, bool pressed);
int usb_hid_transport_encoder(bool clockwise);

#endif /* USB_HID_TRANSPORT_H_ */
