#ifndef BLE_HID_TRANSPORT_H_
#define BLE_HID_TRANSPORT_H_

#include <stdbool.h>
#include <stdint.h>

int ble_hid_transport_start(void);
int ble_hid_transport_stop(void);
bool ble_hid_transport_ready(void);
int ble_hid_transport_release_all(void);
int ble_hid_transport_matrix_key(uint8_t row, uint8_t col, bool pressed);
int ble_hid_transport_encoder(bool clockwise);

#endif /* BLE_HID_TRANSPORT_H_ */
