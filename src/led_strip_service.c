#include "led_strip_service.h"

#include <errno.h>
#include <string.h>

#include <app_event_manager.h>
#include <caf/events/button_event.h>
#include <caf/events/power_event.h>
#include <zephyr/device.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "led_effect_event.h"

LOG_MODULE_REGISTER(led_strip_service, LOG_LEVEL_INF);

#define MODULE led_strip_service

#define LED_STRIP_NODE DT_NODELABEL(rgb_strip)
#define LED_POWER_NODE DT_NODELABEL(rgb_pwr_en)
#define LED_COUNT DT_PROP(LED_STRIP_NODE, chain_length)

#ifndef APP_EVENT_SUBMIT
#define APP_EVENT_SUBMIT EVENT_SUBMIT
#endif

#if !DT_NODE_HAS_STATUS(LED_STRIP_NODE, okay)
#error "rgb_strip devicetree node must be enabled"
#endif

struct key_led_map {
	uint16_t key_id;
	uint8_t index;
};

struct led_effect_state {
	uint32_t start_ms;
	uint16_t fade_ms;
	uint8_t red;
	uint8_t green;
	uint8_t blue;
	bool active;
};

struct led_effect_config {
	bool enabled;
	uint8_t red;
	uint8_t green;
	uint8_t blue;
	uint8_t brightness;
	uint8_t base_brightness;
	uint16_t fade_ms;
};

static const struct device *const strip_dev = DEVICE_DT_GET(LED_STRIP_NODE);
static const struct gpio_dt_spec power_gpio = GPIO_DT_SPEC_GET(LED_POWER_NODE, gpios);

static const struct key_led_map key_led_map[] = {
	{ INPUT_KEY_NUMLOCK, 0 },
	{ INPUT_KEY_KPSLASH, 1 },
	{ INPUT_KEY_KPASTERISK, 2 },
	{ INPUT_KEY_KPMINUS, 3 },
	{ INPUT_KEY_KP7, 4 },
	{ INPUT_KEY_KP8, 5 },
	{ INPUT_KEY_KP9, 6 },
	{ INPUT_KEY_KP4, 7 },
	{ INPUT_KEY_KP5, 8 },
	{ INPUT_KEY_KP6, 9 },
	{ INPUT_KEY_KPPLUS, 10 },
	{ INPUT_KEY_KP1, 11 },
	{ INPUT_KEY_KP2, 12 },
	{ INPUT_KEY_KP3, 13 },
	{ INPUT_KEY_KP0, 14 },
	{ INPUT_KEY_KPDOT, 15 },
	{ INPUT_KEY_KPENTER, 16 },
};

static struct led_rgb pixels[LED_COUNT];
static struct led_effect_state effects[LED_COUNT];
static struct led_effect_config config = {
	.enabled = IS_ENABLED(CONFIG_KBD_LED_STRIP_DEFAULT_ENABLED),
	.red = CONFIG_KBD_LED_EFFECT_DEFAULT_RED,
	.green = CONFIG_KBD_LED_EFFECT_DEFAULT_GREEN,
	.blue = CONFIG_KBD_LED_EFFECT_DEFAULT_BLUE,
	.brightness = CONFIG_KBD_LED_EFFECT_DEFAULT_BRIGHTNESS,
	.base_brightness = CONFIG_KBD_LED_EFFECT_BASE_BRIGHTNESS,
	.fade_ms = CONFIG_KBD_LED_EFFECT_FADE_MS,
};

static bool initialized;
static bool power_on;
static bool low_power;

static K_MUTEX_DEFINE(led_lock);
static void led_effect_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(led_effect_work, led_effect_work_handler);

static uint8_t clamp_percent(uint8_t value)
{
	return MIN(value, 100);
}

static uint8_t scale_percent(uint8_t value, uint8_t percent)
{
	return (uint8_t)(((uint32_t)value * clamp_percent(percent)) / 100U);
}

static int key_to_led_index(uint16_t key_id, uint8_t *index)
{
	for (size_t i = 0; i < ARRAY_SIZE(key_led_map); i++) {
		if (key_led_map[i].key_id == key_id) {
			*index = key_led_map[i].index;
			return 0;
		}
	}

	return -ENOENT;
}

static int set_power(bool enabled)
{
	if (power_on == enabled) {
		return 0;
	}

	int err = gpio_pin_set_dt(&power_gpio, enabled ? 1 : 0);

	if (err) {
		LOG_WRN("LED strip power GPIO update failed: %d", err);
		return err;
	}

	power_on = enabled;

	if (enabled && (CONFIG_KBD_LED_STRIP_POWER_SETTLE_MS > 0)) {
		k_msleep(CONFIG_KBD_LED_STRIP_POWER_SETTLE_MS);
	}

	if (IS_ENABLED(CONFIG_KBD_LED_EFFECT_DEBUG_LOG)) {
		LOG_INF("LED strip power %s", enabled ? "on" : "off");
	}

	return 0;
}

static int flush_pixels(void)
{
	int err = led_strip_update_rgb(strip_dev, pixels, ARRAY_SIZE(pixels));

	if (err) {
		LOG_WRN("LED strip update failed: %d", err);
	}

	return err;
}

static int power_on_and_blank_if_needed(void)
{
	bool was_powered = power_on;
	int err = set_power(true);

	if (err || was_powered) {
		return err;
	}

	memset(pixels, 0, sizeof(pixels));
	return flush_pixels();
}

static void clear_effects(void)
{
	memset(effects, 0, sizeof(effects));
	memset(pixels, 0, sizeof(pixels));
}

static void render_effects(uint32_t now_ms, uint8_t *active_count)
{
	*active_count = 0;

	for (size_t i = 0; i < ARRAY_SIZE(effects); i++) {
		struct led_effect_state *effect = &effects[i];
		struct led_rgb *pixel = &pixels[i];

		pixel->r = scale_percent(config.red, config.base_brightness);
		pixel->g = scale_percent(config.green, config.base_brightness);
		pixel->b = scale_percent(config.blue, config.base_brightness);

		if (!effect->active) {
			continue;
		}

		uint32_t elapsed = now_ms - effect->start_ms;

		if (elapsed >= effect->fade_ms) {
			effect->active = false;
			continue;
		}

		uint32_t remaining = effect->fade_ms - elapsed;
		uint32_t denominator = (uint32_t)effect->fade_ms * 100U;
		uint32_t brightness = config.brightness;
		uint8_t effect_r = (uint8_t)(((uint32_t)effect->red * remaining * brightness) /
					     denominator);
		uint8_t effect_g = (uint8_t)(((uint32_t)effect->green * remaining * brightness) /
					     denominator);
		uint8_t effect_b = (uint8_t)(((uint32_t)effect->blue * remaining * brightness) /
					     denominator);

		pixel->r = MAX(pixel->r, effect_r);
		pixel->g = MAX(pixel->g, effect_g);
		pixel->b = MAX(pixel->b, effect_b);
		(*active_count)++;
	}
}

static void schedule_after_render(uint8_t active_count)
{
	if (active_count > 0) {
		(void)k_work_reschedule(&led_effect_work,
					K_MSEC(CONFIG_KBD_LED_EFFECT_TICK_MS));
	}
}

static void led_effect_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	k_mutex_lock(&led_lock, K_FOREVER);

	if (!initialized) {
		k_mutex_unlock(&led_lock);
		return;
	}

	uint8_t active_count = 0;
	uint32_t now_ms = k_uptime_get_32();

	if (!config.enabled || low_power) {
		clear_effects();

		if (power_on) {
			(void)flush_pixels();
			(void)set_power(false);
		}

		k_mutex_unlock(&led_lock);
		return;
	}

	if (!power_on) {
		(void)power_on_and_blank_if_needed();
		now_ms = k_uptime_get_32();
	}

	render_effects(now_ms, &active_count);
	(void)flush_pixels();

	schedule_after_render(active_count);
	k_mutex_unlock(&led_lock);
}

int led_strip_service_all_off(void)
{
	k_mutex_lock(&led_lock, K_FOREVER);

	clear_effects();

	if (initialized && power_on) {
		(void)flush_pixels();
		(void)set_power(false);
	}

	k_mutex_unlock(&led_lock);
	return 0;
}

int led_strip_service_set_enabled(bool enabled)
{
	k_mutex_lock(&led_lock, K_FOREVER);
	config.enabled = enabled;

	if (!enabled) {
		clear_effects();
	}

	k_mutex_unlock(&led_lock);

	(void)k_work_reschedule(&led_effect_work, K_NO_WAIT);
	return 0;
}

int led_strip_service_set_theme(uint8_t red, uint8_t green, uint8_t blue,
				uint8_t brightness)
{
	k_mutex_lock(&led_lock, K_FOREVER);
	config.red = red;
	config.green = green;
	config.blue = blue;
	config.brightness = clamp_percent(brightness);
	k_mutex_unlock(&led_lock);

	(void)k_work_reschedule(&led_effect_work, K_NO_WAIT);
	return 0;
}

int led_strip_service_key_press(uint16_t key_id)
{
	uint8_t index;
	int err = key_to_led_index(key_id, &index);

	if (err) {
		if ((err == -ENOENT) && IS_ENABLED(CONFIG_KBD_LED_EFFECT_DEBUG_LOG)) {
			LOG_INF("No LED mapping for key_id=%u", key_id);
		}
		return err;
	}

	k_mutex_lock(&led_lock, K_FOREVER);

	if (!initialized || !config.enabled || low_power) {
		k_mutex_unlock(&led_lock);
		return -EACCES;
	}

	effects[index].start_ms = k_uptime_get_32();
	effects[index].fade_ms = config.fade_ms;
	effects[index].red = config.red;
	effects[index].green = config.green;
	effects[index].blue = config.blue;
	effects[index].active = true;

	k_mutex_unlock(&led_lock);

	if (IS_ENABLED(CONFIG_KBD_LED_EFFECT_DEBUG_LOG)) {
		LOG_INF("LED fade key_id=%u index=%u", key_id, index);
	}

	(void)k_work_reschedule(&led_effect_work, K_NO_WAIT);
	return 0;
}

static bool app_event_handler(const struct app_event_header *eh)
{
	if (is_button_event(eh)) {
		const struct button_event *event = cast_button_event(eh);

		if (event->pressed) {
			(void)led_strip_service_key_press(event->key_id);
		}

		return false;
	}

	if (is_theme_rgb_update_event(eh)) {
		const struct theme_rgb_update_event *event = cast_theme_rgb_update_event(eh);

		(void)led_strip_service_set_theme(event->red, event->green,
						  event->blue, event->brightness);

		if (event->save && IS_ENABLED(CONFIG_KBD_LED_EFFECT_DEBUG_LOG)) {
			LOG_INF("Theme save requested; settings persistence is not implemented yet");
		}

		return false;
	}

	if (is_led_strip_en_event(eh)) {
		const struct led_strip_en_event *event = cast_led_strip_en_event(eh);

		(void)led_strip_service_set_enabled(event->enabled);

		if (event->save && IS_ENABLED(CONFIG_KBD_LED_EFFECT_DEBUG_LOG)) {
			LOG_INF("LED enable save requested; settings persistence is not implemented yet");
		}

		return false;
	}

	if (is_power_down_event(eh)) {
		low_power = true;
		(void)led_strip_service_all_off();
		return false;
	}

	if (is_wake_up_event(eh)) {
		low_power = false;
		(void)k_work_reschedule(&led_effect_work, K_NO_WAIT);
		return false;
	}

	__ASSERT_NO_MSG(false);
	return false;
}

APP_EVENT_LISTENER(MODULE, app_event_handler);
APP_EVENT_SUBSCRIBE(MODULE, button_event);
APP_EVENT_SUBSCRIBE(MODULE, theme_rgb_update_event);
APP_EVENT_SUBSCRIBE(MODULE, led_strip_en_event);
APP_EVENT_SUBSCRIBE(MODULE, wake_up_event);
APP_EVENT_SUBSCRIBE_EARLY(MODULE, power_down_event);

static int led_strip_service_init(void)
{
	if (!device_is_ready(strip_dev)) {
		LOG_ERR("LED strip device is not ready");
		return -ENODEV;
	}

	if (!gpio_is_ready_dt(&power_gpio)) {
		LOG_ERR("LED strip power GPIO is not ready");
		return -ENODEV;
	}

	int err = gpio_pin_configure_dt(&power_gpio, GPIO_OUTPUT_INACTIVE);

	if (err) {
		LOG_ERR("LED strip power GPIO setup failed: %d", err);
		return err;
	}

	clear_effects();
	initialized = true;

	(void)k_work_reschedule(&led_effect_work, K_NO_WAIT);

	LOG_INF("LED strip service initialized: leds=%u theme=(%u,%u,%u) brightness=%u base=%u fade_ms=%u enabled=%d",
		LED_COUNT, config.red, config.green, config.blue,
		config.brightness, config.base_brightness, config.fade_ms,
		config.enabled);

	return 0;
}

SYS_INIT(led_strip_service_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
