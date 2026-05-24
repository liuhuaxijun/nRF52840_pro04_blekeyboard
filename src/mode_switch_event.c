#include "mode_switch_event.h"

#include <zephyr/logging/log.h>

/*
 * mode_switch_event 的 CAF 注册文件。
 *
 * mode_switch.c 负责检测和去抖；
 * 本文件只负责告诉 App Event Manager 如何识别和打印这个事件。
 */
LOG_MODULE_REGISTER(mode_switch_event, LOG_LEVEL_INF);

static void mode_switch_event_log(const struct app_event_header *eh)
{
	/* CAF 传入通用事件头，这里转回具体的 mode_switch_event。 */
	const struct mode_switch_event *event = (const struct mode_switch_event *)eh;

	LOG_INF("mode_switch_event: mode=%s adc_raw=%d voltage=%d mV",
		mode_switch_mode_name(event->mode), event->adc_raw, event->voltage_mv);
}

/* 注册事件类型，并绑定上面的日志打印函数。 */
APP_EVENT_TYPE_DEFINE(mode_switch_event,
		      mode_switch_event_log,
		      NULL,
		      APP_EVENT_FLAGS_CREATE());
