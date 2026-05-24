#include "led_effect_event.h"

#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(led_effect_event, LOG_LEVEL_INF);

static void theme_rgb_update_event_log(const struct app_event_header *eh)
{
	const struct theme_rgb_update_event *event = (const struct theme_rgb_update_event *)eh;

	LOG_INF("theme_rgb_update_event: color=(%u,%u,%u) brightness=%u save=%d",
		event->red, event->green, event->blue, event->brightness, event->save);
}

static void led_strip_en_event_log(const struct app_event_header *eh)
{
	const struct led_strip_en_event *event = (const struct led_strip_en_event *)eh;

	LOG_INF("led_strip_en_event: enabled=%d save=%d", event->enabled, event->save);
}

APP_EVENT_TYPE_DEFINE(theme_rgb_update_event,
		      theme_rgb_update_event_log,
		      NULL,
		      APP_EVENT_FLAGS_CREATE());

APP_EVENT_TYPE_DEFINE(led_strip_en_event,
		      led_strip_en_event_log,
		      NULL,
		      APP_EVENT_FLAGS_CREATE());
