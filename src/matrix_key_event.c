#include "matrix_key_event.h"

#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(matrix_key_event, LOG_LEVEL_INF);

static void matrix_key_event_log(const struct app_event_header *eh)
{
	const struct matrix_key_event *event = (const struct matrix_key_event *)eh;

	LOG_INF("matrix_key_event: coord=[%u,%u] pressed=%d",
		event->row, event->col, event->pressed);
}

APP_EVENT_TYPE_DEFINE(matrix_key_event,
		      matrix_key_event_log,
		      NULL,
		      APP_EVENT_FLAGS_CREATE());
