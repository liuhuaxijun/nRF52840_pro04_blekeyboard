#include <stdbool.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "battery.h"
#include "ip5306.h"
#include "mode_switch.h"
#include "power_mgr.h"

/* 低功耗活动状态中心，同时负责初始化板级监控模块。 */
LOG_MODULE_REGISTER(power_mgr, LOG_LEVEL_INF);

static struct k_work_delayable idle_work;
static atomic_t low_power;
static atomic_t initialized;

static void idle_timeout_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (atomic_cas(&low_power, false, true)) {
		LOG_INF("Idle timeout (%d ms), entering low-power state",
			CONFIG_KBD_IDLE_TIMEOUT_MS);
	}
}

void power_mgr_mark_activity(void)
{
	if (!atomic_get(&initialized)) {
		return;
	}

	if (atomic_cas(&low_power, true, false)) {
		LOG_INF("Activity detected, leaving low-power state");
	}

	/* 任意输入活动都会延长应用空闲超时时间。 */
	(void)k_work_reschedule(&idle_work, K_MSEC(CONFIG_KBD_IDLE_TIMEOUT_MS));
}

bool power_mgr_is_low_power(void)
{
	return atomic_get(&low_power);
}

static int power_mgr_init(void)
{
	k_work_init_delayable(&idle_work, idle_timeout_work_handler);
	atomic_set(&low_power, false);
	atomic_set(&initialized, true);

	power_mgr_mark_activity();

	if (IS_ENABLED(CONFIG_KBD_BATTERY_MONITOR)) {
		int err = battery_init();

		if (err) {
			LOG_ERR("Battery monitor init failed: %d", err);
			return err;
		}
	}

	if (IS_ENABLED(CONFIG_KBD_MODE_SWITCH)) {
		int err = mode_switch_init();

		if (err) {
			LOG_ERR("Mode switch init failed: %d", err);
			return err;
		}
	}

	if (IS_ENABLED(CONFIG_KBD_IP5306)) {
		int err = ip5306_init();

		if (err) {
			LOG_ERR("IP5306 init failed: %d", err);
			return err;
		}
	}

	LOG_INF("Power manager initialized, idle timeout: %d ms",
		CONFIG_KBD_IDLE_TIMEOUT_MS);

	return 0;
}

SYS_INIT(power_mgr_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
