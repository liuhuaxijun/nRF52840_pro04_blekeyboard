#include "display.h"

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

#include <app_event_manager.h>
#include <caf/events/power_event.h>
#include <lvgl.h>
#include <lvgl_zephyr.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "battery.h"
#include "mode_switch_event.h"

#if defined(CONFIG_KBD_USB_HID)
#include "usb_hid_transport.h"
#endif

#if defined(CONFIG_KBD_IP5306)
#include "ip5306.h"
#include "ip5306_event.h"
#endif

LOG_MODULE_REGISTER(display_service, LOG_LEVEL_INF);

#define MODULE display_service
#define DISPLAY_NODE DT_CHOSEN(zephyr_display)
#define BACKLIGHT_NODE DT_NODELABEL(screen_bl)
#define UNIX_EPOCH_DAYS_OFFSET 719468LL
#define SECONDS_PER_DAY 86400LL

BUILD_ASSERT(DT_NODE_HAS_STATUS(DISPLAY_NODE, okay),
	     "chosen zephyr,display node must be enabled");
BUILD_ASSERT(DT_NODE_HAS_STATUS(BACKLIGHT_NODE, okay),
	     "screen_bl backlight GPIO node must be enabled");

struct keyboard_datetime {
	uint16_t year;
	uint8_t month;
	uint8_t day;
	uint8_t hour;
	uint8_t minute;
	uint8_t second;
};

struct display_snapshot {
	struct keyboard_datetime datetime;
	enum mode_switch_mode mode;
	int battery_percent;
	bool charging;
	bool low_power;
};

struct display_state {
	struct keyboard_datetime datetime;
	enum mode_switch_mode mode;
	int battery_percent;
	bool charging;
	bool low_power;
	bool dirty;
};

static const struct device *const display_dev = DEVICE_DT_GET(DISPLAY_NODE);
static const struct gpio_dt_spec backlight_gpio =
	GPIO_DT_SPEC_GET(BACKLIGHT_NODE, gpios);

static K_SEM_DEFINE(display_start_sem, 0, 1);
static K_MUTEX_DEFINE(state_lock);

static struct display_state state = {
	.datetime = {
		.year = CONFIG_KBD_DISPLAY_DEFAULT_YEAR,
		.month = CONFIG_KBD_DISPLAY_DEFAULT_MONTH,
		.day = CONFIG_KBD_DISPLAY_DEFAULT_DAY,
		.hour = CONFIG_KBD_DISPLAY_DEFAULT_HOUR,
		.minute = CONFIG_KBD_DISPLAY_DEFAULT_MINUTE,
		.second = CONFIG_KBD_DISPLAY_DEFAULT_SECOND,
	},
	.mode = MODE_SWITCH_MODE_USB,
	.battery_percent = -1,
	.charging = false,
	.low_power = false,
	.dirty = true,
};

static lv_obj_t *date_label;
static lv_obj_t *time_label;
static lv_obj_t *battery_panel;
static lv_obj_t *battery_label;
static lv_obj_t *battery_pct_label;
static lv_obj_t *charge_label;
static lv_obj_t *battery_arc;
static lv_obj_t *battery_arc_label;
static lv_obj_t *mode_boxes[3];
static lv_obj_t *mode_labels[3];
static lv_obj_t *mode_dots[3];

static bool backlight_on;
static bool display_blanked = true;

static bool is_leap_year(uint16_t year)
{
	return ((year % 4U) == 0U && (year % 100U) != 0U) ||
	       ((year % 400U) == 0U);
}

static uint8_t month_days(uint16_t year, uint8_t month)
{
	static const uint8_t days[] = {
		31, 28, 31, 30, 31, 30,
		31, 31, 30, 31, 30, 31,
	};

	if (month == 2U && is_leap_year(year)) {
		return 29U;
	}

	return days[month - 1U];
}

static bool datetime_is_valid(const struct keyboard_datetime *datetime)
{
	if (datetime->year < 1970U || datetime->year > 9999U) {
		return false;
	}

	if (datetime->month < 1U || datetime->month > 12U) {
		return false;
	}

	if (datetime->day < 1U ||
	    datetime->day > month_days(datetime->year, datetime->month)) {
		return false;
	}

	return datetime->hour <= 23U &&
	       datetime->minute <= 59U &&
	       datetime->second <= 59U;
}

static void datetime_advance_one_second(struct keyboard_datetime *datetime)
{
	datetime->second++;
	if (datetime->second <= 59U) {
		return;
	}

	datetime->second = 0U;
	datetime->minute++;
	if (datetime->minute <= 59U) {
		return;
	}

	datetime->minute = 0U;
	datetime->hour++;
	if (datetime->hour <= 23U) {
		return;
	}

	datetime->hour = 0U;
	datetime->day++;
	if (datetime->day <= month_days(datetime->year, datetime->month)) {
		return;
	}

	datetime->day = 1U;
	datetime->month++;
	if (datetime->month <= 12U) {
		return;
	}

	datetime->month = 1U;
	datetime->year++;
}

static int64_t floor_div_i64(int64_t value, int64_t divisor)
{
	int64_t quotient = value / divisor;
	int64_t remainder = value % divisor;

	if (remainder < 0) {
		quotient--;
	}

	return quotient;
}

static int civil_from_days(int64_t days_since_epoch,
			   struct keyboard_datetime *datetime)
{
	int64_t z = days_since_epoch + UNIX_EPOCH_DAYS_OFFSET;
	int64_t era = (z >= 0) ? (z / 146097LL) :
				 ((z - 146096LL) / 146097LL);
	uint32_t doe = (uint32_t)(z - era * 146097LL);
	uint32_t yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
	int64_t year = (int64_t)yoe + era * 400LL;
	uint32_t doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
	uint32_t mp = (5U * doy + 2U) / 153U;
	uint32_t day = doy - (153U * mp + 2U) / 5U + 1U;
	uint32_t month = (mp < 10U) ? (mp + 3U) : (mp - 9U);

	if (month <= 2U) {
		year++;
	}

	if (year < 1970LL || year > 9999LL) {
		return -ERANGE;
	}

	datetime->year = (uint16_t)year;
	datetime->month = (uint8_t)month;
	datetime->day = (uint8_t)day;

	return 0;
}

int keyboard_display_set_datetime(uint16_t year, uint8_t month, uint8_t day,
				  uint8_t hour, uint8_t minute, uint8_t second)
{
	struct keyboard_datetime datetime = {
		.year = year,
		.month = month,
		.day = day,
		.hour = hour,
		.minute = minute,
		.second = second,
	};

	if (!datetime_is_valid(&datetime)) {
		return -EINVAL;
	}

	k_mutex_lock(&state_lock, K_FOREVER);
	state.datetime = datetime;
	state.dirty = true;
	k_mutex_unlock(&state_lock);

	return 0;
}

int keyboard_display_sync_unix_ms(uint64_t utc_ms, int32_t timezone_min)
{
	struct keyboard_datetime datetime = { 0 };
	int64_t utc_sec;
	int64_t local_sec;
	int64_t days;
	int64_t seconds_of_day;
	int err;

	if (timezone_min < -1440 || timezone_min > 1440) {
		return -EINVAL;
	}

	if ((utc_ms / 1000U) > (uint64_t)INT64_MAX) {
		return -ERANGE;
	}

	utc_sec = (int64_t)(utc_ms / 1000U);
	local_sec = utc_sec + ((int64_t)timezone_min * 60LL);
	days = floor_div_i64(local_sec, SECONDS_PER_DAY);
	seconds_of_day = local_sec - days * SECONDS_PER_DAY;

	err = civil_from_days(days, &datetime);
	if (err) {
		return err;
	}

	datetime.hour = (uint8_t)(seconds_of_day / 3600LL);
	datetime.minute = (uint8_t)((seconds_of_day % 3600LL) / 60LL);
	datetime.second = (uint8_t)(seconds_of_day % 60LL);

	return keyboard_display_set_datetime(datetime.year, datetime.month,
					     datetime.day, datetime.hour,
					     datetime.minute, datetime.second);
}

static lv_color_t battery_color(int percent)
{
	if (percent < 0) {
		return lv_color_hex(0xb8c0c8);
	}

	if (percent < 10) {
		return lv_color_hex(0xff3030);
	}

	if (percent <= 20) {
		return lv_color_hex(0xffd000);
	}

	return lv_color_hex(0x00ff66);
}

static bool read_charging_state(void)
{
#if defined(CONFIG_KBD_IP5306)
	return ip5306_is_charging();
#elif defined(CONFIG_KBD_USB_HID)
	/*
	 * IP5306 is disabled on this board while RGB uses the shared SPI1/TWIM1
	 * instance. VBUS is an external-power hint, not a true charger state.
	 */
	return usb_hid_transport_vbus_present();
#else
	return false;
#endif
}

static const char *battery_symbol(int percent)
{
	if (percent < 0) {
		return LV_SYMBOL_BATTERY_EMPTY;
	}

	if (percent >= 90) {
		return LV_SYMBOL_BATTERY_FULL;
	}

	if (percent >= 60) {
		return LV_SYMBOL_BATTERY_3;
	}

	if (percent >= 30) {
		return LV_SYMBOL_BATTERY_2;
	}

	if (percent >= 10) {
		return LV_SYMBOL_BATTERY_1;
	}

	return LV_SYMBOL_BATTERY_EMPTY;
}

static int battery_arc_value(int percent)
{
	if (percent < 0) {
		return 0;
	}

	return CLAMP(percent, 0, 100);
}

static lv_color_t mode_accent_color(uint8_t index)
{
	switch (index) {
	case 0:
		return lv_color_hex(0x43f7ff);
	case 1:
		return lv_color_hex(0xffd000);
	case 2:
		return lv_color_hex(0x5aa7ff);
	default:
		return lv_color_hex(0x00ff66);
	}
}

static lv_obj_t *create_panel(lv_obj_t *parent, int16_t x, int16_t y,
			      int16_t width, int16_t height,
			      lv_color_t bg, lv_color_t border, int16_t radius)
{
	lv_obj_t *obj = lv_obj_create(parent);

	lv_obj_remove_style_all(obj);
	lv_obj_set_pos(obj, x, y);
	lv_obj_set_size(obj, width, height);
	lv_obj_set_style_radius(obj, radius, LV_PART_MAIN);
	lv_obj_set_style_bg_color(obj, bg, LV_PART_MAIN);
	lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_border_color(obj, border, LV_PART_MAIN);
	lv_obj_set_style_border_opa(obj, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_border_width(obj, 1, LV_PART_MAIN);
	lv_obj_set_style_pad_all(obj, 0, LV_PART_MAIN);
	lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);

	return obj;
}

static void set_backlight(bool enabled)
{
	if (backlight_on == enabled) {
		return;
	}

	if (gpio_pin_set_dt(&backlight_gpio, enabled ? 1 : 0) == 0) {
		backlight_on = enabled;
	}
}

static void set_display_blank(bool blank)
{
	if (display_blanked == blank) {
		return;
	}

	if (blank) {
		set_backlight(false);
		(void)display_blanking_on(display_dev);
	} else {
		(void)display_blanking_off(display_dev);
		set_backlight(true);
	}

	display_blanked = blank;
}

static void style_mode(uint8_t index, bool active)
{
	lv_color_t active_color = mode_accent_color(index);
	lv_color_t bg = active ? active_color : lv_color_hex(0x030912);
	lv_color_t border = active ? active_color : lv_color_hex(0x263849);
	lv_color_t text = active ? lv_color_hex(0x000000) : lv_color_hex(0xcfd7df);
	lv_color_t dot = active ? lv_color_hex(0x000000) : lv_color_hex(0x455565);

	lv_obj_set_style_bg_color(mode_boxes[index], bg, LV_PART_MAIN);
	lv_obj_set_style_border_color(mode_boxes[index], border, LV_PART_MAIN);
	lv_obj_set_style_border_width(mode_boxes[index], active ? 0 : 1, LV_PART_MAIN);
	lv_obj_set_style_outline_width(mode_boxes[index], active ? 2 : 0, LV_PART_MAIN);
	lv_obj_set_style_outline_color(mode_boxes[index], active_color, LV_PART_MAIN);
	lv_obj_set_style_outline_opa(mode_boxes[index], LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_text_color(mode_labels[index], text, LV_PART_MAIN);
	lv_obj_set_style_bg_color(mode_dots[index], dot, LV_PART_MAIN);
}

static void update_mode_icons(enum mode_switch_mode mode)
{
	style_mode(0, mode == MODE_SWITCH_MODE_USB);
	style_mode(1, mode == MODE_SWITCH_MODE_24G);
	style_mode(2, mode == MODE_SWITCH_MODE_BLE);
}

static void update_ui(const struct display_snapshot *snapshot)
{
	lv_label_set_text_fmt(date_label, "%04u-%02u-%02u",
			      snapshot->datetime.year,
			      snapshot->datetime.month,
			      snapshot->datetime.day);
	lv_label_set_text_fmt(time_label, "%02u:%02u:%02u",
			      snapshot->datetime.hour,
			      snapshot->datetime.minute,
			      snapshot->datetime.second);

	lv_label_set_text(battery_label, battery_symbol(snapshot->battery_percent));
	lv_obj_set_style_text_color(battery_label,
				    battery_color(snapshot->battery_percent),
				    LV_PART_MAIN);
	if (snapshot->battery_percent >= 0) {
		lv_label_set_text_fmt(battery_pct_label, "%d%%",
				      snapshot->battery_percent);
	} else {
		lv_label_set_text(battery_pct_label, "--%");
	}
	lv_obj_set_style_text_color(battery_pct_label,
				    battery_color(snapshot->battery_percent),
				    LV_PART_MAIN);
	lv_obj_set_style_border_color(battery_panel,
				      battery_color(snapshot->battery_percent),
				      LV_PART_MAIN);
	lv_arc_set_value(battery_arc, battery_arc_value(snapshot->battery_percent));
	lv_obj_set_style_arc_color(battery_arc,
				   battery_color(snapshot->battery_percent),
				   LV_PART_INDICATOR);
	if (snapshot->battery_percent >= 0) {
		lv_label_set_text_fmt(battery_arc_label, "%d%%",
				      snapshot->battery_percent);
	} else {
		lv_label_set_text(battery_arc_label, "--");
	}
	lv_obj_set_style_text_color(battery_arc_label,
				    battery_color(snapshot->battery_percent),
				    LV_PART_MAIN);

	if (snapshot->charging) {
		lv_obj_remove_flag(charge_label, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(charge_label, LV_OBJ_FLAG_HIDDEN);
	}

	update_mode_icons(snapshot->mode);
}

static void create_mode_box(uint8_t index, int16_t x, int16_t y,
			    int16_t width, int16_t height, const char *text)
{
	mode_boxes[index] = create_panel(lv_screen_active(), x, y, width, height,
					 lv_color_hex(0x030912),
					 lv_color_hex(0x263849), 7);

	mode_labels[index] = lv_label_create(mode_boxes[index]);
	lv_label_set_text(mode_labels[index], text);
	lv_label_set_long_mode(mode_labels[index], LV_LABEL_LONG_CLIP);
	lv_obj_set_width(mode_labels[index], width - 8);
	lv_obj_set_style_text_align(mode_labels[index], LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
	lv_obj_set_style_text_font(mode_labels[index], &lv_font_montserrat_28, LV_PART_MAIN);
	lv_obj_align(mode_labels[index], LV_ALIGN_CENTER, 0, 1);

	mode_dots[index] = create_panel(mode_boxes[index], width - 17, 8, 8, 8,
					lv_color_hex(0x394a5a),
					lv_color_hex(0x394a5a), LV_RADIUS_CIRCLE);
	lv_obj_set_style_border_width(mode_dots[index], 0, LV_PART_MAIN);
}

static void create_ui(void)
{
	struct display_capabilities caps;
	uint16_t width;
	uint16_t height;
	int16_t margin;
	int16_t gap;
	int16_t icon_y;
	int16_t icon_h;
	int16_t icon_w;
	int16_t top_w;
	lv_obj_t *top_panel;
	lv_obj_t *time_panel;
	lv_obj_t *accent;
	lv_obj_t *screen = lv_screen_active();

	display_get_capabilities(display_dev, &caps);
	width = caps.x_resolution;
	height = caps.y_resolution;
	margin = 8;
	gap = 6;
	icon_h = 50;
	icon_y = (int16_t)height - icon_h - 7;
	icon_w = ((int16_t)width - (margin * 2) - (gap * 2)) / 3;
	top_w = (int16_t)width - 14;

	lv_obj_remove_style_all(screen);
	lv_obj_set_style_bg_color(screen, lv_color_hex(0x000000), LV_PART_MAIN);
	lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_scrollbar_mode(screen, LV_SCROLLBAR_MODE_OFF);

	top_panel = create_panel(screen, 7, 5, top_w, 34,
				 lv_color_hex(0x020913),
				 lv_color_hex(0x16324c), 6);
	lv_obj_set_style_border_width(top_panel, 0, LV_PART_MAIN);
	accent = create_panel(top_panel, 8, 29, top_w - 16, 3,
			      lv_color_hex(0x43f7ff),
			      lv_color_hex(0x43f7ff), 1);
	lv_obj_set_style_border_width(accent, 0, LV_PART_MAIN);

	date_label = lv_label_create(top_panel);
	lv_obj_set_style_text_font(date_label, &lv_font_montserrat_18, LV_PART_MAIN);
	lv_obj_set_style_text_color(date_label, lv_color_hex(0xf7fbff), LV_PART_MAIN);
	lv_obj_align(date_label, LV_ALIGN_LEFT_MID, 8, -1);

	battery_panel = create_panel(top_panel, top_w - 104, 4, 96, 25,
				     lv_color_hex(0x000000),
				     lv_color_hex(0x00ff66), 5);

	battery_label = lv_label_create(battery_panel);
	lv_obj_set_style_text_font(battery_label, &lv_font_montserrat_18, LV_PART_MAIN);
	lv_obj_align(battery_label, LV_ALIGN_LEFT_MID, 7, 0);

	battery_pct_label = lv_label_create(battery_panel);
	lv_obj_set_style_text_font(battery_pct_label, &lv_font_montserrat_14, LV_PART_MAIN);
	lv_obj_align(battery_pct_label, LV_ALIGN_CENTER, 9, 0);

	charge_label = lv_label_create(battery_panel);
	lv_label_set_text(charge_label, LV_SYMBOL_CHARGE);
	lv_obj_set_style_text_font(charge_label, &lv_font_montserrat_18, LV_PART_MAIN);
	lv_obj_set_style_text_color(charge_label, lv_color_hex(0x00ff66), LV_PART_MAIN);
	lv_obj_align(charge_label, LV_ALIGN_RIGHT_MID, -7, 0);

	battery_arc = lv_arc_create(screen);
	lv_obj_set_size(battery_arc, 76, 76);
	lv_obj_set_pos(battery_arc, 7, 41);
	lv_arc_set_rotation(battery_arc, 135);
	lv_arc_set_bg_angles(battery_arc, 0, 270);
	lv_arc_set_range(battery_arc, 0, 100);
	lv_arc_set_value(battery_arc, 0);
	lv_obj_remove_style(battery_arc, NULL, LV_PART_KNOB);
	lv_obj_set_style_arc_color(battery_arc, lv_color_hex(0x183047), LV_PART_MAIN);
	lv_obj_set_style_arc_width(battery_arc, 5, LV_PART_MAIN);
	lv_obj_set_style_arc_rounded(battery_arc, true, LV_PART_MAIN);
	lv_obj_set_style_arc_width(battery_arc, 8, LV_PART_INDICATOR);
	lv_obj_set_style_arc_rounded(battery_arc, true, LV_PART_INDICATOR);
	lv_obj_clear_flag(battery_arc, LV_OBJ_FLAG_CLICKABLE);

	battery_arc_label = lv_label_create(screen);
	lv_label_set_text(battery_arc_label, "--");
	lv_label_set_long_mode(battery_arc_label, LV_LABEL_LONG_CLIP);
	lv_obj_set_width(battery_arc_label, 58);
	lv_obj_set_style_text_align(battery_arc_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
	lv_obj_set_style_text_font(battery_arc_label, &lv_font_montserrat_18, LV_PART_MAIN);
	lv_obj_align_to(battery_arc_label, battery_arc, LV_ALIGN_CENTER, 0, 2);

	time_panel = create_panel(screen, 88, 43, (int16_t)width - 96, 60,
				  lv_color_hex(0x020913),
				  lv_color_hex(0x43f7ff), 8);
	lv_obj_set_style_border_width(time_panel, 2, LV_PART_MAIN);
	lv_obj_set_style_outline_width(time_panel, 1, LV_PART_MAIN);
	lv_obj_set_style_outline_color(time_panel, lv_color_hex(0x16324c), LV_PART_MAIN);
	lv_obj_set_style_outline_opa(time_panel, LV_OPA_COVER, LV_PART_MAIN);

	time_label = lv_label_create(time_panel);
	lv_obj_set_style_text_font(time_label, &lv_font_montserrat_28, LV_PART_MAIN);
	lv_obj_set_style_text_color(time_label, lv_color_hex(0xffffff), LV_PART_MAIN);
	lv_obj_align(time_label, LV_ALIGN_CENTER, 0, 1);

	create_mode_box(0, margin, icon_y, icon_w, icon_h, "USB");
	create_mode_box(1, margin + icon_w + gap, icon_y, icon_w, icon_h, "2.4G");
	create_mode_box(2, margin + (icon_w + gap) * 2, icon_y, icon_w, icon_h, "BLE");
}

static bool copy_snapshot(struct display_snapshot *snapshot)
{
	bool dirty;

	k_mutex_lock(&state_lock, K_FOREVER);
	snapshot->datetime = state.datetime;
	snapshot->mode = state.mode;
	snapshot->battery_percent = state.battery_percent;
	snapshot->charging = state.charging;
	snapshot->low_power = state.low_power;
	dirty = state.dirty;
	state.dirty = false;
	k_mutex_unlock(&state_lock);

	return dirty;
}

static bool advance_clock_if_due(int64_t *next_tick_ms)
{
	int64_t now = k_uptime_get();
	bool changed = false;

	while (now >= *next_tick_ms) {
		k_mutex_lock(&state_lock, K_FOREVER);
		datetime_advance_one_second(&state.datetime);
		state.dirty = true;
		k_mutex_unlock(&state_lock);

		*next_tick_ms += 1000LL;
		changed = true;
	}

	return changed;
}

static void poll_battery_state(void)
{
	int percent = battery_get_level_percent();

	k_mutex_lock(&state_lock, K_FOREVER);
	if (state.battery_percent != percent) {
		state.battery_percent = percent;
		state.dirty = true;
	}
	k_mutex_unlock(&state_lock);
}

static void poll_charging_state(void)
{
	bool charging = read_charging_state();

	k_mutex_lock(&state_lock, K_FOREVER);
	if (state.charging != charging) {
		state.charging = charging;
		state.dirty = true;
	}
	k_mutex_unlock(&state_lock);
}

static void display_thread(void *arg1, void *arg2, void *arg3)
{
	struct display_snapshot snapshot;
	int64_t next_clock_tick;
	bool dirty;

	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);
	ARG_UNUSED(arg3);

	k_sem_take(&display_start_sem, K_FOREVER);

	if (!gpio_is_ready_dt(&backlight_gpio)) {
		LOG_ERR("Display backlight GPIO is not ready");
		return;
	}

	if (gpio_pin_configure_dt(&backlight_gpio, GPIO_OUTPUT_INACTIVE) != 0) {
		LOG_ERR("Display backlight GPIO setup failed");
		return;
	}

	/*
	 * Bring-up aid: turn on BLK before touching LVGL/SPI so a dark screen can
	 * be separated from a controller-init or pixel-data problem.
	 */
	set_backlight(true);

	if (!device_is_ready(display_dev)) {
		LOG_ERR("Display device is not ready");
		return;
	}

	lvgl_lock();
	create_ui();
	(void)copy_snapshot(&snapshot);
	update_ui(&snapshot);
	(void)lv_timer_handler();
	lvgl_unlock();

	set_display_blank(false);
	next_clock_tick = k_uptime_get() + 1000LL;

	LOG_INF("Display service started");

	while (true) {
		advance_clock_if_due(&next_clock_tick);
		poll_battery_state();
		poll_charging_state();
		dirty = copy_snapshot(&snapshot);
		set_display_blank(snapshot.low_power);

		if (!snapshot.low_power && dirty) {
			lvgl_lock();
			update_ui(&snapshot);
			lvgl_unlock();
		}

#if !defined(CONFIG_LV_Z_RUN_LVGL_ON_WORKQUEUE)
		if (!snapshot.low_power) {
			uint32_t sleep_ms;

			lvgl_lock();
			sleep_ms = lv_timer_handler();
			lvgl_unlock();
			k_msleep(MIN(sleep_ms, (uint32_t)CONFIG_KBD_DISPLAY_REFRESH_MS));
		} else {
			k_msleep(250);
		}
#else
		k_msleep(CONFIG_KBD_DISPLAY_REFRESH_MS);
#endif
	}
}

K_THREAD_DEFINE(display_thread_id, CONFIG_KBD_DISPLAY_THREAD_STACK_SIZE,
		display_thread, NULL, NULL, NULL,
		CONFIG_KBD_DISPLAY_THREAD_PRIORITY, 0, 0);

static bool app_event_handler(const struct app_event_header *eh)
{
	if (is_mode_switch_event(eh)) {
		const struct mode_switch_event *event = cast_mode_switch_event(eh);

		k_mutex_lock(&state_lock, K_FOREVER);
		state.mode = event->mode;
		state.dirty = true;
		k_mutex_unlock(&state_lock);
		return false;
	}

#if defined(CONFIG_KBD_IP5306)
	if (is_ip5306_event(eh)) {
		const struct ip5306_event *event = cast_ip5306_event(eh);

		k_mutex_lock(&state_lock, K_FOREVER);
		state.charging = event->charging;
		state.dirty = true;
		k_mutex_unlock(&state_lock);
		return false;
	}
#endif

	if (is_power_down_event(eh)) {
		k_mutex_lock(&state_lock, K_FOREVER);
		state.low_power = true;
		state.dirty = true;
		k_mutex_unlock(&state_lock);
		return false;
	}

	if (is_wake_up_event(eh)) {
		k_mutex_lock(&state_lock, K_FOREVER);
		state.low_power = false;
		state.dirty = true;
		k_mutex_unlock(&state_lock);
		return false;
	}

	return false;
}

APP_EVENT_LISTENER(MODULE, app_event_handler);
APP_EVENT_SUBSCRIBE(MODULE, mode_switch_event);
#if defined(CONFIG_KBD_IP5306)
APP_EVENT_SUBSCRIBE(MODULE, ip5306_event);
#endif
APP_EVENT_SUBSCRIBE(MODULE, wake_up_event);
APP_EVENT_SUBSCRIBE_EARLY(MODULE, power_down_event);

static int display_service_init(void)
{
	k_mutex_lock(&state_lock, K_FOREVER);

	if (mode_switch_is_valid()) {
		state.mode = mode_switch_get_mode();
	}

	state.charging = read_charging_state();
	state.dirty = true;

	k_mutex_unlock(&state_lock);
	k_sem_give(&display_start_sem);

	LOG_INF("Display service initialized");
	return 0;
}

SYS_INIT(display_service_init, APPLICATION, CONFIG_KBD_DISPLAY_INIT_PRIORITY);
