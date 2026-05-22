#include <errno.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "battery.h"

LOG_MODULE_REGISTER(battery, LOG_LEVEL_INF);

#define VBATT_NODE DT_NODELABEL(vbatt)

#if !DT_NODE_HAS_STATUS(VBATT_NODE, okay)
#error "vbatt voltage-divider node must be enabled"
#endif

#define BATTERY_EMPTY_MV 3300
#define BATTERY_FULL_MV 4200

#if CONFIG_KBD_BATTERY_ADC_SCALE_DENOMINATOR <= 0
#error "CONFIG_KBD_BATTERY_ADC_SCALE_DENOMINATOR must be greater than zero"
#endif

static const struct adc_dt_spec vbatt_adc = ADC_DT_SPEC_GET_BY_IDX(VBATT_NODE, 0);
static const struct gpio_dt_spec vbatt_power = GPIO_DT_SPEC_GET(VBATT_NODE, power_gpios);

static struct k_work_delayable battery_sample_work;
static int16_t adc_raw;
static atomic_t initialized;
static atomic_t voltage_mv_latest = ATOMIC_INIT(-1);
static atomic_t level_percent_latest = ATOMIC_INIT(-1);

static int voltage_to_percent_10(int32_t voltage_mv)
{
	int32_t bucket;

	if (voltage_mv <= BATTERY_EMPTY_MV) {
		return 0;
	}

	if (voltage_mv >= BATTERY_FULL_MV) {
		return 100;
	}

	bucket = ((voltage_mv - BATTERY_EMPTY_MV) * 10 + 450) /
		 (BATTERY_FULL_MV - BATTERY_EMPTY_MV);

	return bucket * 10;
}

static int battery_sample_mv(int32_t *vbat_mv, int32_t *adc_mv_out)
{
	struct adc_sequence sequence = { 0 };
	int32_t adc_mv;
	int err;

	err = gpio_pin_set_dt(&vbatt_power, 1);
	if (err) {
		return err;
	}

	k_sleep(K_MSEC(CONFIG_KBD_BATTERY_ADC_ENABLE_SETTLE_MS));

	err = adc_sequence_init_dt(&vbatt_adc, &sequence);
	if (err) {
		goto out_disable_divider;
	}

	sequence.buffer = &adc_raw;
	sequence.buffer_size = sizeof(adc_raw);

	err = adc_read_dt(&vbatt_adc, &sequence);
	if (err) {
		goto out_disable_divider;
	}

	adc_mv = adc_raw;
	err = adc_raw_to_millivolts_dt(&vbatt_adc, &adc_mv);
	if (err) {
		goto out_disable_divider;
	}

	*adc_mv_out = adc_mv;
	*vbat_mv = (int32_t)(((int64_t)adc_mv *
			      CONFIG_KBD_BATTERY_ADC_SCALE_NUMERATOR +
			      (CONFIG_KBD_BATTERY_ADC_SCALE_DENOMINATOR / 2)) /
			     CONFIG_KBD_BATTERY_ADC_SCALE_DENOMINATOR);

out_disable_divider:
	{
		int gpio_err = gpio_pin_set_dt(&vbatt_power, 0);

		if (!err && gpio_err) {
			err = gpio_err;
		}
	}

	return err;
}

static void battery_sample_work_handler(struct k_work *work)
{
	int32_t vbat_mv;
	int32_t adc_mv;
	int level_percent;
	int err;

	ARG_UNUSED(work);

	err = battery_sample_mv(&vbat_mv, &adc_mv);
	if (err) {
		LOG_WRN("Battery sample failed: %d", err);
		goto out_reschedule;
	}

	level_percent = voltage_to_percent_10(vbat_mv);
	atomic_set(&voltage_mv_latest, vbat_mv);
	atomic_set(&level_percent_latest, level_percent);

	if (IS_ENABLED(CONFIG_KBD_BATTERY_DEBUG_LOG)) {
		LOG_INF("battery raw=%d adc_mv=%d vbat_mv=%d level=%d%%",
			adc_raw, adc_mv, vbat_mv, level_percent);
	}

out_reschedule:
	(void)k_work_reschedule(&battery_sample_work,
		K_MSEC(CONFIG_KBD_BATTERY_SAMPLE_INTERVAL_MS));
}

int battery_get_level_percent(void)
{
	return atomic_get(&level_percent_latest);
}

int battery_get_voltage_mv(void)
{
	return atomic_get(&voltage_mv_latest);
}

int battery_init(void)
{
	int err;

	if (atomic_cas(&initialized, false, true) == false) {
		return 0;
	}

	if (!adc_is_ready_dt(&vbatt_adc)) {
		LOG_ERR("Battery ADC is not ready");
		err = -ENODEV;
		goto out_uninit;
	}

	err = adc_channel_setup_dt(&vbatt_adc);
	if (err) {
		LOG_ERR("Battery ADC channel setup failed: %d", err);
		goto out_uninit;
	}

	if (!device_is_ready(vbatt_power.port)) {
		LOG_ERR("Battery ADC enable GPIO is not ready");
		err = -ENODEV;
		goto out_uninit;
	}

	err = gpio_pin_configure_dt(&vbatt_power, GPIO_OUTPUT_INACTIVE);
	if (err) {
		LOG_ERR("Battery ADC enable GPIO setup failed: %d", err);
		goto out_uninit;
	}

	k_work_init_delayable(&battery_sample_work, battery_sample_work_handler);
	(void)k_work_schedule(&battery_sample_work, K_NO_WAIT);

	LOG_INF("Battery monitor initialized, sample interval: %d ms",
		CONFIG_KBD_BATTERY_SAMPLE_INTERVAL_MS);

	return 0;

out_uninit:
	atomic_set(&initialized, false);
	return err;
}
