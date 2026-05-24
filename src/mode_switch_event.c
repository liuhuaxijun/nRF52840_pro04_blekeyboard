#include "mode_switch_event.h"

#include <zephyr/logging/log.h>

/* 携带去抖后模式切换结果的 CAF 事件类型。 */
LOG_MODULE_REGISTER(mode_switch_event, LOG_LEVEL_INF);

static void mode_switch_event_log(const struct app_event_header *eh)
{
	const struct mode_switch_event *event = (const struct mode_switch_event *)eh;

	LOG_INF("mode_switch_event: mode=%s adc_raw=%d voltage=%d mV",
		mode_switch_mode_name(event->mode), event->adc_raw, event->voltage_mv);
}

APP_EVENT_TYPE_DEFINE(mode_switch_event,
		      mode_switch_event_log,
		      NULL,
		      APP_EVENT_FLAGS_CREATE());
