#ifndef LED_STRIP_SERVICE_H_
#define LED_STRIP_SERVICE_H_

#include <stdbool.h>
#include <stdint.h>

int led_strip_service_set_enabled(bool enabled);
int led_strip_service_set_theme(uint8_t red, uint8_t green, uint8_t blue,
				uint8_t brightness);
int led_strip_service_key_press(uint8_t row, uint8_t col);
int led_strip_service_all_off(void);

#endif /* LED_STRIP_SERVICE_H_ */
