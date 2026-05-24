#include "led_strip_service.h"

#include <errno.h>
#include <string.h>

#include <app_event_manager.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "led_effect_event.h"
#include "matrix_key_event.h"

LOG_MODULE_REGISTER(led_strip_service, LOG_LEVEL_INF);

#define MODULE led_strip_service

#define LED_STRIP_NODE DT_NODELABEL(rgb_strip)
#define LED_POWER_NODE DT_NODELABEL(rgb_pwr_en)
#define LED_COUNT DT_PROP(LED_STRIP_NODE, chain_length)
#define ENCODER_PRESS_ROW 0
#define ENCODER_PRESS_COL 3

#ifndef APP_EVENT_SUBMIT
#define APP_EVENT_SUBMIT EVENT_SUBMIT
#endif

#if !DT_NODE_HAS_STATUS(LED_STRIP_NODE, okay)
#error "rgb_strip devicetree node must be enabled"
#endif

struct key_led_map {
	uint8_t row;
	uint8_t col;
	uint8_t index;
};

struct led_effect_state {
	uint32_t start_ms;
	uint16_t fade_ms;
	bool active;
};

struct led_effect_config {
	bool enabled;
	uint8_t red;
	uint8_t green;
	uint8_t blue;
	uint8_t brightness;
	uint16_t fade_ms;
};

static const struct device *const strip_dev = DEVICE_DT_GET(LED_STRIP_NODE);
static const struct gpio_dt_spec power_gpio = GPIO_DT_SPEC_GET(LED_POWER_NODE, gpios);

static const struct key_led_map key_led_map[] = {
	{ 1, 0, 0 },
	{ 1, 1, 1 },
	{ 1, 2, 2 },
	{ 1, 3, 3 },
	{ 2, 0, 4 },
	{ 2, 1, 5 },
	{ 2, 2, 6 },
	{ 3, 0, 7 },
	{ 3, 1, 8 },
	{ 3, 2, 9 },
	{ 3, 3, 10 },
	{ 4, 0, 11 },
	{ 4, 1, 12 },
	{ 4, 2, 13 },
	{ 5, 0, 14 },
	{ 5, 1, 15 },
	{ 5, 3, 16 },
};

static struct led_rgb pixels[LED_COUNT];
static struct led_effect_state effects[LED_COUNT];
static struct led_effect_config config = {
	.enabled = IS_ENABLED(CONFIG_KBD_LED_STRIP_DEFAULT_ENABLED),
	.red = CONFIG_KBD_LED_EFFECT_DEFAULT_RED,
	.green = CONFIG_KBD_LED_EFFECT_DEFAULT_GREEN,
	.blue = CONFIG_KBD_LED_EFFECT_DEFAULT_BLUE,
	.brightness = CONFIG_KBD_LED_EFFECT_DEFAULT_BRIGHTNESS,
	.fade_ms = CONFIG_KBD_LED_EFFECT_FADE_MS,
};

static bool initialized;
static bool power_on;
static uint32_t dark_since_ms;

static K_MUTEX_DEFINE(led_lock);
static void led_effect_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(led_effect_work, led_effect_work_handler);

static uint8_t clamp_percent(uint8_t value)
{
	return MIN(value, 100);
}

static int key_to_led_index(uint8_t row, uint8_t col, uint8_t *index)
{
	if ((row == ENCODER_PRESS_ROW) && (col == ENCODER_PRESS_COL)) {
		return -ENOTSUP;
	}

	for (size_t i = 0; i < ARRAY_SIZE(key_led_map); i++) {
		if ((key_led_map[i].row == row) && (key_led_map[i].col == col)) {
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
	dark_since_ms = 0;
}

static void render_effects(uint32_t now_ms, uint8_t *active_count)
{
	*active_count = 0;

	for (size_t i = 0; i < ARRAY_SIZE(effects); i++) {
		struct led_effect_state *effect = &effects[i];
		struct led_rgb *pixel = &pixels[i];

		memset(pixel, 0, sizeof(*pixel));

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

		pixel->r = (uint8_t)(((uint32_t)config.red * remaining * brightness) / denominator);
		pixel->g = (uint8_t)(((uint32_t)config.green * remaining * brightness) / denominator);
		pixel->b = (uint8_t)(((uint32_t)config.blue * remaining * brightness) / denominator);
		(*active_count)++;
	}
}

static void schedule_after_render(uint8_t active_count, uint32_t now_ms)
{
	if (active_count > 0) {
		(void)k_work_reschedule(&led_effect_work,
					K_MSEC(CONFIG_KBD_LED_EFFECT_TICK_MS));
		return;
	}

	if (!power_on) {
		return;
	}

	if (dark_since_ms == 0) {
		dark_since_ms = now_ms;
	}

	if (CONFIG_KBD_LED_STRIP_IDLE_OFF_MS == 0) {
		(void)k_work_reschedule(&led_effect_work, K_NO_WAIT);
		return;
	}

	uint32_t elapsed = now_ms - dark_since_ms;

	if (elapsed >= CONFIG_KBD_LED_STRIP_IDLE_OFF_MS) {
		(void)k_work_reschedule(&led_effect_work, K_NO_WAIT);
		return;
	}

	(void)k_work_reschedule(&led_effect_work,
				K_MSEC(CONFIG_KBD_LED_STRIP_IDLE_OFF_MS - elapsed));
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

	if (!config.enabled) {
		clear_effects();

		if (power_on) {
			(void)flush_pixels();
			(void)set_power(false);
		}

		k_mutex_unlock(&led_lock);
		return;
	}

	render_effects(now_ms, &active_count);

	if (active_count > 0) {
		dark_since_ms = 0;

		if (!power_on) {
			(void)power_on_and_blank_if_needed();
			now_ms = k_uptime_get_32();
			render_effects(now_ms, &active_count);
		}

		(void)flush_pixels();
	} else if (power_on) {
		if (dark_since_ms == 0) {
			dark_since_ms = now_ms;
			(void)flush_pixels();
		}

		if ((now_ms - dark_since_ms) >= CONFIG_KBD_LED_STRIP_IDLE_OFF_MS) {
			(void)flush_pixels();
			(void)set_power(false);
			k_mutex_unlock(&led_lock);
			return;
		}
	}

	schedule_after_render(active_count, now_ms);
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

	return 0;
}

int led_strip_service_key_press(uint8_t row, uint8_t col)
{
	uint8_t index;
	int err = key_to_led_index(row, col, &index);

	if (err) {
		if ((err == -ENOENT) && IS_ENABLED(CONFIG_KBD_LED_EFFECT_DEBUG_LOG)) {
			LOG_INF("No LED mapping for coord=[%u,%u]", row, col);
		}
		return err;
	}

	k_mutex_lock(&led_lock, K_FOREVER);

	if (!initialized || !config.enabled) {
		k_mutex_unlock(&led_lock);
		return -EACCES;
	}

	memset(effects, 0, sizeof(effects));

	effects[index].start_ms = k_uptime_get_32();
	effects[index].fade_ms = config.fade_ms;
	effects[index].active = true;
	dark_since_ms = 0;

	k_mutex_unlock(&led_lock);

	if (IS_ENABLED(CONFIG_KBD_LED_EFFECT_DEBUG_LOG)) {
		LOG_INF("LED fade coord=[%u,%u] index=%u", row, col, index);
	}

	(void)k_work_reschedule(&led_effect_work, K_NO_WAIT);
	return 0;
}

static bool app_event_handler(const struct app_event_header *eh)
{
	if (is_matrix_key_event(eh)) {
		const struct matrix_key_event *event = cast_matrix_key_event(eh);

		if (event->pressed) {
			(void)led_strip_service_key_press(event->row, event->col);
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

	__ASSERT_NO_MSG(false);
	return false;
}

APP_EVENT_LISTENER(MODULE, app_event_handler);
APP_EVENT_SUBSCRIBE(MODULE, matrix_key_event);
APP_EVENT_SUBSCRIBE(MODULE, theme_rgb_update_event);
APP_EVENT_SUBSCRIBE(MODULE, led_strip_en_event);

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

	LOG_INF("LED strip service initialized: leds=%u theme=(%u,%u,%u) brightness=%u fade_ms=%u enabled=%d",
		LED_COUNT, config.red, config.green, config.blue,
		config.brightness, config.fade_ms, config.enabled);

	return 0;
}

SYS_INIT(led_strip_service_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
