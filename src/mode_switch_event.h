#ifndef MODE_SWITCH_EVENT_H_
#define MODE_SWITCH_EVENT_H_

#include <stdint.h>

#include <app_event_manager.h>

#include "mode_switch.h"

struct mode_switch_event {
	struct app_event_header header;
	enum mode_switch_mode mode;
	int32_t voltage_mv;
	int16_t adc_raw;
};

APP_EVENT_TYPE_DECLARE(mode_switch_event);

#endif /* MODE_SWITCH_EVENT_H_ */
