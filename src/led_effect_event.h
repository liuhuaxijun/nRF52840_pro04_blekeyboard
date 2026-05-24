#ifndef LED_EFFECT_EVENT_H_
#define LED_EFFECT_EVENT_H_

#include <stdbool.h>
#include <stdint.h>

#include <app_event_manager.h>

struct theme_rgb_update_event {
	struct app_event_header header;
	uint8_t red;
	uint8_t green;
	uint8_t blue;
	uint8_t brightness;
	bool save;
};

struct led_strip_en_event {
	struct app_event_header header;
	bool enabled;
	bool save;
};

APP_EVENT_TYPE_DECLARE(theme_rgb_update_event);
APP_EVENT_TYPE_DECLARE(led_strip_en_event);

#endif /* LED_EFFECT_EVENT_H_ */
