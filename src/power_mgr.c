#include <stdbool.h>

#include <app_event_manager.h>
#include <caf/events/power_event.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "battery.h"
#include "ip5306.h"
#include "mode_switch.h"
#include "power_mgr.h"

/*
 * 应用电源管理中心。
 *
 * 这个模块现在还不是“真正关外设/进系统深睡”的完整低功耗实现，
 * 第一阶段主要做两件事：
 *
 * 1. 维护一个应用级 low_power 标志
 *    - 有按键/旋钮活动时，power_mgr_mark_activity() 会刷新空闲计时；
 *    - 超过 CONFIG_KBD_IDLE_TIMEOUT_MS 没有活动后，idle_work 把 low_power 置 true。
 *
 * 2. 统一初始化和电源状态相关的板级监控模块
 *    - battery.c：读取电池电压/百分比；
 *    - mode_switch.c：读取 USB/2.4G/BLE 三段模式开关；
 *    - ip5306.c：读取充电/满电状态，并保持 IP5306 可响应。
 *
 * 后续如果要真正省电，可以让 RGB、屏幕、BLE 广播策略等模块查询
 * power_mgr_is_low_power()，或者订阅未来的 power event。
 */
LOG_MODULE_REGISTER(power_mgr, LOG_LEVEL_INF);

#ifndef APP_EVENT_SUBMIT
#define APP_EVENT_SUBMIT EVENT_SUBMIT
#endif

/*
 * idle_work 是一个“延迟任务”：
 * 每次有用户活动时重新安排它；
 * 如果一直没有新的活动，它到期后执行 idle_timeout_work_handler()。
 */
static struct k_work_delayable idle_work;

/* low_power=true 表示应用已经进入“空闲低功耗状态”。 */
static atomic_t low_power;

/* initialized 防止其他模块在 power_mgr 初始化前误刷新 idle 计时。 */
static atomic_t initialized;

static void idle_timeout_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/*
	 * atomic_cas(&low_power, false, true) 的意思：
	 *   只有当前还不是低功耗状态时，才切换成低功耗状态并打印日志。
	 * 如果已经是 true，就不重复打印。
	 */
	if (atomic_cas(&low_power, false, true)) {
		LOG_INF("Idle timeout (%d ms), entering low-power state",
			CONFIG_KBD_IDLE_TIMEOUT_MS);
		APP_EVENT_SUBMIT(new_power_down_event());
	}
}

void power_mgr_mark_activity(void)
{
	/*
	 * 如果 power_mgr 还没初始化，直接忽略。
	 * 这样可以避免启动早期某些输入回调提前调用导致 work 未初始化。
	 */
	if (!atomic_get(&initialized)) {
		return;
	}

	/*
	 * 如果之前已经因为超时进入 low_power，
	 * 那么新的按键/旋钮活动会把它拉回 active 状态。
	 */
	if (atomic_cas(&low_power, true, false)) {
		LOG_INF("Activity detected, leaving low-power state");
		APP_EVENT_SUBMIT(new_wake_up_event());
	}

	/*
	 * 重新安排 idle_work。
	 *
	 * 举例：
	 *   超时时间是 10 秒；
	 *   第 0 秒按键 -> idle_work 被安排在第 10 秒执行；
	 *   第 6 秒又按键 -> idle_work 被改到第 16 秒执行。
	 *
	 * 这就是“只要用户一直操作，就不会进入 low_power”。
	 */
	(void)k_work_reschedule(&idle_work, K_MSEC(CONFIG_KBD_IDLE_TIMEOUT_MS));
}

bool power_mgr_is_low_power(void)
{
	/* 其他模块可以用这个状态决定是否降低亮度、关屏、暂停灯效等。 */
	return atomic_get(&low_power);
}

static int power_mgr_init(void)
{
	/*
	 * 初始化空闲超时 work。
	 * 此时 handler 还不会执行，只有 schedule/reschedule 后才会开始计时。
	 */
	k_work_init_delayable(&idle_work, idle_timeout_work_handler);

	/* 上电后默认认为设备处于 active 状态。 */
	atomic_set(&low_power, false);

	/* 标记 power_mgr 已经可用，后续 mark_activity() 才会真正生效。 */
	atomic_set(&initialized, true);

	/*
	 * 启动第一轮空闲计时。
	 * 如果后续没有任何输入活动，到期后就进入 low_power。
	 */
	power_mgr_mark_activity();

	if (IS_ENABLED(CONFIG_KBD_BATTERY_MONITOR)) {
		/*
		 * 电池电压采样是电源体验的基础能力。
		 * 这里统一启动，后续 BLE Battery Service / 屏幕 / 低电提示可复用。
		 */
		int err = battery_init();

		if (err) {
			LOG_ERR("Battery monitor init failed: %d", err);
			return err;
		}
	}

	if (IS_ENABLED(CONFIG_KBD_MODE_SWITCH)) {
		/*
		 * 模式开关影响连接策略：USB、BLE 或预留 2.4G。
		 * 当前模块只负责读取和发布状态，真正的 transport 选择后续由连接管理层接管。
		 */
		int err = mode_switch_init();

		if (err) {
			LOG_ERR("Mode switch init failed: %d", err);
			return err;
		}
	}

	if (IS_ENABLED(CONFIG_KBD_IP5306)) {
		/*
		 * IP5306 提供充电/满电状态，同时需要 wakeup 保活。
		 * 这些都和电源管理相关，因此由 power_mgr 统一拉起。
		 */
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

/*
 * SYS_INIT 让 power_mgr 在 Zephyr APPLICATION 阶段自动初始化。
 * 所以 main.c 不需要手动调用 power_mgr_init()。
 */
SYS_INIT(power_mgr_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
