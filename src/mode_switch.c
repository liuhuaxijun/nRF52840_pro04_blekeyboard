#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <app_event_manager.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "mode_switch.h"
#include "mode_switch_event.h"

/* 读取物理 USB / 2.4G / BLE 模式开关的 ADC 梯形分压。 */
LOG_MODULE_REGISTER(mode_switch, LOG_LEVEL_INF);

#define MODE_SWITCH_NODE DT_NODELABEL(mode_switch)

#if !DT_NODE_HAS_STATUS(MODE_SWITCH_NODE, okay)
#error "mode_switch node must be enabled in devicetree"
#endif

#ifndef APP_EVENT_SUBMIT
#define APP_EVENT_SUBMIT EVENT_SUBMIT
#endif

#define USB_MAX_MV 825
#define BLE_MIN_MV 2475
#define STABLE_COUNT 3

static const struct adc_dt_spec mode_switch_adc = ADC_DT_SPEC_GET_BY_IDX(MODE_SWITCH_NODE, 0);
static struct k_work_delayable poll_work;

static atomic_t initialized;
static atomic_t last_error = ATOMIC_INIT(0);

static enum mode_switch_mode current_mode;
static enum mode_switch_mode pending_mode;
static uint8_t pending_count;
static bool first_read_done;
static int16_t adc_raw_latest;
static int32_t voltage_mv_latest;

static enum mode_switch_mode classify_voltage(int32_t voltage_mv)
{
	/* 阈值对应三段开关在电阻梯形网络上的三个电压区间。 */
	if (voltage_mv < USB_MAX_MV) {
		return MODE_SWITCH_MODE_USB;
	}

	if (voltage_mv <= BLE_MIN_MV) {
		return MODE_SWITCH_MODE_24G;
	}

	return MODE_SWITCH_MODE_BLE;
}

const char *mode_switch_mode_name(enum mode_switch_mode mode)
{
	switch (mode) {
	case MODE_SWITCH_MODE_USB:
		return "USB";
	case MODE_SWITCH_MODE_24G:
		return "2.4G";
	case MODE_SWITCH_MODE_BLE:
		return "BLE";
	default:
		return "unknown";
	}
}

static int mode_switch_sample(int16_t *raw, int32_t *voltage_mv)
{
	struct adc_sequence sequence = { 0 };
	int err;

	err = adc_sequence_init_dt(&mode_switch_adc, &sequence);
	if (err) {
		return err;
	}

	sequence.buffer = raw;
	sequence.buffer_size = sizeof(*raw);

	err = adc_read_dt(&mode_switch_adc, &sequence);
	if (err) {
		return err;
	}

	*voltage_mv = *raw;
	return adc_raw_to_millivolts_dt(&mode_switch_adc, voltage_mv);
}

static void mode_switch_submit_event(enum mode_switch_mode mode, int16_t raw, int32_t voltage_mv)
{
	struct mode_switch_event *event = new_mode_switch_event();

	event->mode = mode;
	event->adc_raw = raw;
	event->voltage_mv = voltage_mv;

	APP_EVENT_SUBMIT(event);
}

static void mode_switch_publish(enum mode_switch_mode mode, int16_t raw, int32_t voltage_mv,
				bool initial)
{
	if (initial) {
		LOG_INF("Mode switch initial: mode=%s adc_raw=%d voltage=%d mV",
			mode_switch_mode_name(mode), raw, voltage_mv);
	} else {
		LOG_INF("Mode switch changed: mode=%s adc_raw=%d voltage=%d mV",
			mode_switch_mode_name(mode), raw, voltage_mv);
	}

	mode_switch_submit_event(mode, raw, voltage_mv);
}

static void mode_switch_update_state(enum mode_switch_mode mode, int16_t raw, int32_t voltage_mv)
{
	/* 新模式必须连续读到多次，降低触点噪声导致的误切换。 */
	if (!first_read_done) {
		first_read_done = true;
		current_mode = mode;
		pending_count = 0;
		mode_switch_publish(mode, raw, voltage_mv, true);
		return;
	}

	if (mode == current_mode) {
		pending_count = 0;
		return;
	}

	if ((pending_count == 0) || (pending_mode != mode)) {
		pending_mode = mode;
		pending_count = 1;
		return;
	}

	pending_count++;
	if (pending_count < STABLE_COUNT) {
		return;
	}

	current_mode = mode;
	pending_count = 0;
	mode_switch_publish(mode, raw, voltage_mv, false);
}

static void mode_switch_poll_work_handler(struct k_work *work)
{
	int16_t raw;
	int32_t voltage_mv;
	enum mode_switch_mode mode;
	int err;

	ARG_UNUSED(work);

	err = mode_switch_sample(&raw, &voltage_mv);
	if (err) {
		if (atomic_get(&last_error) != err) {
			atomic_set(&last_error, err);
			LOG_WRN("Mode switch read failed: %d", err);
		}
		goto out_reschedule;
	}

	atomic_set(&last_error, 0);
	adc_raw_latest = raw;
	voltage_mv_latest = voltage_mv;
	mode = classify_voltage(voltage_mv);

	if (IS_ENABLED(CONFIG_KBD_MODE_SWITCH_DEBUG_LOG) && first_read_done && mode == current_mode) {
		LOG_INF("Mode switch poll: mode=%s adc_raw=%d voltage=%d mV",
			mode_switch_mode_name(mode), raw, voltage_mv);
	}

	mode_switch_update_state(mode, raw, voltage_mv);

out_reschedule:
	(void)k_work_reschedule(&poll_work, K_MSEC(CONFIG_KBD_MODE_SWITCH_SAMPLE_INTERVAL_MS));
}

int mode_switch_init(void)
{
	int err;

	if (atomic_cas(&initialized, false, true) == false) {
		return 0;
	}

	if (!adc_is_ready_dt(&mode_switch_adc)) {
		LOG_ERR("Mode switch ADC is not ready");
		err = -ENODEV;
		goto out_uninit;
	}

	err = adc_channel_setup_dt(&mode_switch_adc);
	if (err) {
		LOG_ERR("Mode switch ADC channel setup failed: %d", err);
		goto out_uninit;
	}

	first_read_done = false;
	pending_count = 0;
	current_mode = MODE_SWITCH_MODE_USB;
	pending_mode = MODE_SWITCH_MODE_USB;
	adc_raw_latest = 0;
	voltage_mv_latest = 0;

	k_work_init_delayable(&poll_work, mode_switch_poll_work_handler);
	(void)k_work_schedule(&poll_work, K_NO_WAIT);

	LOG_INF("Mode switch initialized, sample interval: %d ms",
		CONFIG_KBD_MODE_SWITCH_SAMPLE_INTERVAL_MS);

	return 0;

out_uninit:
	atomic_set(&initialized, false);
	return err;
}

enum mode_switch_mode mode_switch_get_mode(void)
{
	if (!first_read_done) {
		return MODE_SWITCH_MODE_USB;
	}

	return current_mode;
}

bool mode_switch_is_valid(void)
{
	return first_read_done;
}
