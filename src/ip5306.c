#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <app_event_manager.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "ip5306.h"
#include "ip5306_event.h"

/* IP5306 监控模块：轮询充电/满电位，并周期唤醒电源管理芯片。 */
LOG_MODULE_REGISTER(ip5306, LOG_LEVEL_INF);

#define IP5306_NODE DT_NODELABEL(ip5306)

#if !DT_NODE_HAS_STATUS(IP5306_NODE, okay)
#error "ip5306 node must be enabled in devicetree"
#endif

#ifndef APP_EVENT_SUBMIT
#define APP_EVENT_SUBMIT EVENT_SUBMIT
#endif

#define REG_READ0 0x70
#define REG_READ1 0x71
#define CHARGING_BIT BIT(3)
#define FULL_BIT BIT(3)

static const struct i2c_dt_spec ip5306_i2c = I2C_DT_SPEC_GET(IP5306_NODE);
static const struct gpio_dt_spec wakeup_gpio = GPIO_DT_SPEC_GET(IP5306_NODE, wakeup_gpios);

static struct k_work_delayable poll_work;
static struct k_work_delayable wakeup_assert_work;
static struct k_work_delayable wakeup_release_work;

static atomic_t initialized;
static atomic_t charging_state = ATOMIC_INIT(-1);
static atomic_t full_state = ATOMIC_INIT(-1);
static atomic_t last_error = ATOMIC_INIT(0);

static bool charging_cached;
static bool full_cached;
static bool first_read_done;

static int ip5306_read_registers(uint8_t *reg70, uint8_t *reg71)
{
	int err;

	err = i2c_reg_read_byte_dt(&ip5306_i2c, REG_READ0, reg70);
	if (err) {
		return err;
	}

	return i2c_reg_read_byte_dt(&ip5306_i2c, REG_READ1, reg71);
}

static void ip5306_submit_event(bool charging, bool full, uint8_t reg70, uint8_t reg71)
{
	struct ip5306_event *event = new_ip5306_event();

	event->charging = charging;
	event->full = full;
	event->reg70 = reg70;
	event->reg71 = reg71;

	APP_EVENT_SUBMIT(event);
}

static void ip5306_update_state(bool charging, bool full, uint8_t reg70, uint8_t reg71)
{
	bool state_changed = false;

	/* 只发布初始状态和真实变化，避免事件刷屏。 */
	if (!first_read_done) {
		first_read_done = true;
		charging_cached = charging;
		full_cached = full;
		state_changed = true;
		LOG_INF("IP5306 initial status: charging=%d full=%d reg70=0x%02x reg71=0x%02x",
			charging, full, reg70, reg71);
	} else if (charging != charging_cached || full != full_cached) {
		charging_cached = charging;
		full_cached = full;
		state_changed = true;
		LOG_INF("IP5306 status changed: charging=%d full=%d reg70=0x%02x reg71=0x%02x",
			charging, full, reg70, reg71);
	}

	if (state_changed) {
		atomic_set(&charging_state, charging ? 1 : 0);
		atomic_set(&full_state, full ? 1 : 0);
		ip5306_submit_event(charging, full, reg70, reg71);
	} else if (IS_ENABLED(CONFIG_KBD_IP5306_DEBUG_LOG)) {
		LOG_INF("IP5306 poll: charging=%d full=%d reg70=0x%02x reg71=0x%02x",
			charging, full, reg70, reg71);
	}
}

static void ip5306_poll_work_handler(struct k_work *work)
{
	uint8_t reg70;
	uint8_t reg71;
	bool charging;
	bool full;
	int err;

	ARG_UNUSED(work);

	err = ip5306_read_registers(&reg70, &reg71);
	if (err) {
		if (atomic_get(&last_error) != err) {
			atomic_set(&last_error, err);
			LOG_WRN("IP5306 read failed: %d", err);
		}
		goto out_reschedule;
	}

	atomic_set(&last_error, 0);

	charging = (reg70 & CHARGING_BIT) != 0;
	full = (reg71 & FULL_BIT) != 0;

	ip5306_update_state(charging, full, reg70, reg71);

out_reschedule:
	(void)k_work_reschedule(&poll_work, K_MSEC(CONFIG_KBD_IP5306_POLL_INTERVAL_MS));
}

static void ip5306_wakeup_assert_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* 周期拉动 wakeup 引脚，确保 IP5306 保持可响应状态。 */
	(void)gpio_pin_set_dt(&wakeup_gpio, 1);
	(void)k_work_schedule(&wakeup_release_work,
		K_MSEC(CONFIG_KBD_IP5306_WAKEUP_PULSE_MS));
}

static void ip5306_wakeup_release_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	(void)gpio_pin_set_dt(&wakeup_gpio, 0);
	(void)k_work_schedule(&wakeup_assert_work,
		K_MSEC(CONFIG_KBD_IP5306_WAKEUP_INTERVAL_MS - CONFIG_KBD_IP5306_WAKEUP_PULSE_MS));
}

bool ip5306_is_charging(void)
{
	return atomic_get(&charging_state) == 1;
}

bool ip5306_is_full(void)
{
	return atomic_get(&full_state) == 1;
}

int ip5306_init(void)
{
	int err;

	if (atomic_cas(&initialized, false, true) == false) {
		return 0;
	}

	if (!i2c_is_ready_dt(&ip5306_i2c)) {
		LOG_ERR("IP5306 I2C bus is not ready");
		err = -ENODEV;
		goto out_uninit;
	}

	if (!gpio_is_ready_dt(&wakeup_gpio)) {
		LOG_ERR("IP5306 wakeup GPIO is not ready");
		err = -ENODEV;
		goto out_uninit;
	}

	err = gpio_pin_configure_dt(&wakeup_gpio, GPIO_OUTPUT_INACTIVE);
	if (err) {
		LOG_ERR("IP5306 wakeup GPIO config failed: %d", err);
		goto out_uninit;
	}

	charging_cached = false;
	full_cached = false;
	first_read_done = false;

	k_work_init_delayable(&poll_work, ip5306_poll_work_handler);
	k_work_init_delayable(&wakeup_assert_work, ip5306_wakeup_assert_handler);
	k_work_init_delayable(&wakeup_release_work, ip5306_wakeup_release_work_handler);

	(void)k_work_schedule(&poll_work, K_NO_WAIT);
	(void)k_work_schedule(&wakeup_assert_work, K_NO_WAIT);

	LOG_INF("IP5306 initialized, poll interval: %d ms, wakeup interval: %d ms",
		CONFIG_KBD_IP5306_POLL_INTERVAL_MS,
		CONFIG_KBD_IP5306_WAKEUP_INTERVAL_MS);

	return 0;

out_uninit:
	atomic_set(&initialized, false);
	return err;
}
