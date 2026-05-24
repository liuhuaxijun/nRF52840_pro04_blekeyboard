#ifndef MATRIX_KEY_EVENT_H_
#define MATRIX_KEY_EVENT_H_

#include <stdbool.h>
#include <stdint.h>

#include <app_event_manager.h>

struct matrix_key_event {
	struct app_event_header header;
	uint8_t row;
	uint8_t col;
	bool pressed;
};

APP_EVENT_TYPE_DECLARE(matrix_key_event);

#endif /* MATRIX_KEY_EVENT_H_ */
