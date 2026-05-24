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

/*
 * IP5306 电源管理芯片监控模块。
 *
 * 本模块做两件事：
 *   1. 周期通过 I2C 读取 IP5306 寄存器，判断 charging/full 状态；
 *   2. 周期拉动 WAKEUP/KEY 引脚，让 IP5306 保持可响应状态。
 *
 * 注意：battery.c 负责测“电池电压/电量百分比”；
 * 这里负责测“是否正在充电/是否满电”。
 */
LOG_MODULE_REGISTER(ip5306, LOG_LEVEL_INF);

/* DTS 中 ip5306 节点描述了 I2C 地址和 wakeup GPIO。 */
#define IP5306_NODE DT_NODELABEL(ip5306)

#if !DT_NODE_HAS_STATUS(IP5306_NODE, okay)
#error "ip5306 node must be enabled in devicetree"
#endif

#ifndef APP_EVENT_SUBMIT
#define APP_EVENT_SUBMIT EVENT_SUBMIT
#endif

/* IP5306 状态寄存器地址；bit 含义来自芯片手册/原理图资料。 */
#define REG_READ0 0x70
#define REG_READ1 0x71
#define CHARGING_BIT BIT(3)
#define FULL_BIT BIT(3)

/* 从 devicetree 获取 I2C 设备描述和 wakeup GPIO 描述。 */
static const struct i2c_dt_spec ip5306_i2c = I2C_DT_SPEC_GET(IP5306_NODE);
static const struct gpio_dt_spec wakeup_gpio = GPIO_DT_SPEC_GET(IP5306_NODE, wakeup_gpios);

/* poll_work 读寄存器；assert/release 两个 work 组成周期 wakeup 脉冲。 */
static struct k_work_delayable poll_work;
static struct k_work_delayable wakeup_assert_work;
static struct k_work_delayable wakeup_release_work;

/* charging_state/full_state 为 -1 表示还没有读到有效状态。 */
static atomic_t initialized;
static atomic_t charging_state = ATOMIC_INIT(-1);
static atomic_t full_state = ATOMIC_INIT(-1);
static atomic_t last_error = ATOMIC_INIT(0);

/* cached 字段用于比较状态是否变化，避免每次轮询都发布事件。 */
static bool charging_cached;
static bool full_cached;
static bool first_read_done;

static int ip5306_read_registers(uint8_t *reg70, uint8_t *reg71)
{
	int err;

	/* 先读充电状态相关寄存器 0x70。 */
	err = i2c_reg_read_byte_dt(&ip5306_i2c, REG_READ0, reg70);
	if (err) {
		return err;
	}

	/* 再读满电状态相关寄存器 0x71。 */
	return i2c_reg_read_byte_dt(&ip5306_i2c, REG_READ1, reg71);
}

static void ip5306_submit_event(bool charging, bool full, uint8_t reg70, uint8_t reg71)
{
	/* 创建一个 CAF 事件，把解析后的状态和原始寄存器一起带出去。 */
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
		/* 更新可被 ip5306_is_*() 查询的缓存状态。 */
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
		/* 同一个 I2C 错误只打印一次，避免总线异常时刷屏。 */
		if (atomic_get(&last_error) != err) {
			atomic_set(&last_error, err);
			LOG_WRN("IP5306 read failed: %d", err);
		}
		goto out_reschedule;
	}

	/* 读取成功后清除最近错误记录。 */
	atomic_set(&last_error, 0);

	/* 把寄存器 bit 转成更好理解的布尔状态。 */
	charging = (reg70 & CHARGING_BIT) != 0;
	full = (reg71 & FULL_BIT) != 0;

	ip5306_update_state(charging, full, reg70, reg71);

out_reschedule:
	/* 无论本次 I2C 是否成功，都继续安排下一次轮询。 */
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

	/* 释放 wakeup 引脚，然后等待一个周期再次拉动。 */
	(void)gpio_pin_set_dt(&wakeup_gpio, 0);
	(void)k_work_schedule(&wakeup_assert_work,
		K_MSEC(CONFIG_KBD_IP5306_WAKEUP_INTERVAL_MS - CONFIG_KBD_IP5306_WAKEUP_PULSE_MS));
}

bool ip5306_is_charging(void)
{
	/* 只有明确读到 1 才返回 true；未知状态 -1 返回 false。 */
	return atomic_get(&charging_state) == 1;
}

bool ip5306_is_full(void)
{
	/* 只有明确读到 1 才返回 true；未知状态 -1 返回 false。 */
	return atomic_get(&full_state) == 1;
}

int ip5306_init(void)
{
	int err;

	if (atomic_cas(&initialized, false, true) == false) {
		return 0;
	}

	/* 检查 IP5306 所在 I2C 总线是否已经 ready。 */
	if (!i2c_is_ready_dt(&ip5306_i2c)) {
		LOG_ERR("IP5306 I2C bus is not ready");
		err = -ENODEV;
		goto out_uninit;
	}

	/* wakeup GPIO 是保持 IP5306 可响应的关键控制脚。 */
	if (!gpio_is_ready_dt(&wakeup_gpio)) {
		LOG_ERR("IP5306 wakeup GPIO is not ready");
		err = -ENODEV;
		goto out_uninit;
	}

	/* 默认释放 wakeup，引脚有效电平由 DTS 的 GPIO_ACTIVE_LOW/HIGH 描述。 */
	err = gpio_pin_configure_dt(&wakeup_gpio, GPIO_OUTPUT_INACTIVE);
	if (err) {
		LOG_ERR("IP5306 wakeup GPIO config failed: %d", err);
		goto out_uninit;
	}

	/* 初始化缓存状态，等待第一次 I2C 读取确认真实状态。 */
	charging_cached = false;
	full_cached = false;
	first_read_done = false;

	/* 初始化三个周期任务：状态轮询、wakeup 拉低/拉高脉冲。 */
	k_work_init_delayable(&poll_work, ip5306_poll_work_handler);
	k_work_init_delayable(&wakeup_assert_work, ip5306_wakeup_assert_handler);
	k_work_init_delayable(&wakeup_release_work, ip5306_wakeup_release_work_handler);

	/* 上电后立刻读一次状态，并立刻开始 wakeup 保活节奏。 */
	(void)k_work_schedule(&poll_work, K_NO_WAIT);
	(void)k_work_schedule(&wakeup_assert_work, K_NO_WAIT);

	LOG_INF("IP5306 initialized, poll interval: %d ms, wakeup interval: %d ms",
		CONFIG_KBD_IP5306_POLL_INTERVAL_MS,
		CONFIG_KBD_IP5306_WAKEUP_INTERVAL_MS);

	return 0;

out_uninit:
	/* 初始化失败时撤销标记，允许后续再次初始化。 */
	atomic_set(&initialized, false);
	return err;
}
