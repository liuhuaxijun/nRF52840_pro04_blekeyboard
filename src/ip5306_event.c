#include "ip5306_event.h"

#include <zephyr/logging/log.h>

/* 携带 IP5306 最新充电/满电状态的 CAF 事件类型。 */
LOG_MODULE_REGISTER(ip5306_event, LOG_LEVEL_INF);

static void ip5306_event_log(const struct app_event_header *eh)
{
	const struct ip5306_event *event = (const struct ip5306_event *)eh;

	LOG_INF("ip5306_event: charging=%d full=%d reg70=0x%02x reg71=0x%02x",
		event->charging, event->full, event->reg70, event->reg71);
}

APP_EVENT_TYPE_DEFINE(ip5306_event,
		      ip5306_event_log,
		      NULL,
		      APP_EVENT_FLAGS_CREATE());
