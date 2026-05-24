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

/*
 * 模式开关检测模块。
 *
 * 硬件上，三段拨动开关不是接 3 个 GPIO，而是通过电阻网络输出
 * 三个不同的 ADC 电压。固件周期读取 ADC 电压，再按阈值判断：
 *   低电压  -> USB
 *   中间值  -> 2.4G
 *   高电压  -> BLE
 *
 * 为了避免拨动瞬间接触抖动，代码不会读到一次变化就立刻切换；
 * 必须连续多次读到同一个新模式，才发布 mode_switch_event。
 */
LOG_MODULE_REGISTER(mode_switch, LOG_LEVEL_INF);

/* DTS 中 mode_switch 节点绑定了模式开关的 ADC 通道。 */
#define MODE_SWITCH_NODE DT_NODELABEL(mode_switch)

#if !DT_NODE_HAS_STATUS(MODE_SWITCH_NODE, okay)
#error "mode_switch node must be enabled in devicetree"
#endif

#ifndef APP_EVENT_SUBMIT
#define APP_EVENT_SUBMIT EVENT_SUBMIT
#endif

/* 电压低于该阈值时认为拨到 USB 档。 */
#define USB_MAX_MV 825
/* 电压高于该阈值时认为拨到 BLE 档；中间区间保留给 2.4G。 */
#define BLE_MIN_MV 2475
/* 新模式需要连续稳定读到多少次才正式生效。 */
#define STABLE_COUNT 3

/* 从 devicetree 取得 ADC 通道配置，不在 C 代码里硬编码 AIN 编号。 */
static const struct adc_dt_spec mode_switch_adc = ADC_DT_SPEC_GET_BY_IDX(MODE_SWITCH_NODE, 0);
/* 周期轮询 work，用来定时读取模式开关电压。 */
static struct k_work_delayable poll_work;

/* initialized 防重复初始化；last_error 用来避免同一个错误反复刷日志。 */
static atomic_t initialized;
static atomic_t last_error = ATOMIC_INIT(0);

/* current_mode 是已经确认生效的模式；pending_mode 是正在等待去抖确认的新模式。 */
static enum mode_switch_mode current_mode;
static enum mode_switch_mode pending_mode;
static uint8_t pending_count;
/* 第一次读数完成前，外部查询只能拿到默认值。 */
static bool first_read_done;
/* 保存最近一次 ADC 原始值和毫伏值，主要用于调试/事件上报。 */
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
	/* 一次 ADC 采样描述，由 adc_sequence_init_dt() 按 DTS 参数填充。 */
	struct adc_sequence sequence = { 0 };
	int err;

	/* 初始化采样配置：增益、参考源、分辨率等来自 mini_keyboard.dts。 */
	err = adc_sequence_init_dt(&mode_switch_adc, &sequence);
	if (err) {
		return err;
	}

	/* raw 保存 ADC 原始码值。 */
	sequence.buffer = raw;
	sequence.buffer_size = sizeof(*raw);

	/* 触发一次 ADC 转换。 */
	err = adc_read_dt(&mode_switch_adc, &sequence);
	if (err) {
		return err;
	}

	/* 把 ADC 原始码值转换成实际毫伏值，方便按阈值分类。 */
	*voltage_mv = *raw;
	return adc_raw_to_millivolts_dt(&mode_switch_adc, voltage_mv);
}

static void mode_switch_submit_event(enum mode_switch_mode mode, int16_t raw, int32_t voltage_mv)
{
	/* 创建 CAF 事件对象，把去抖后的模式和原始读数一起带出去。 */
	struct mode_switch_event *event = new_mode_switch_event();

	event->mode = mode;
	event->adc_raw = raw;
	event->voltage_mv = voltage_mv;

	APP_EVENT_SUBMIT(event);
}

static void mode_switch_publish(enum mode_switch_mode mode, int16_t raw, int32_t voltage_mv,
				bool initial)
{
	/* initial 用来区分上电第一次读到的状态和后续真实切换。 */
	if (initial) {
		LOG_INF("Mode switch initial: mode=%s adc_raw=%d voltage=%d mV",
			mode_switch_mode_name(mode), raw, voltage_mv);
	} else {
		LOG_INF("Mode switch changed: mode=%s adc_raw=%d voltage=%d mV",
			mode_switch_mode_name(mode), raw, voltage_mv);
	}

	/* 日志打印后，把事件发布给其他模块。 */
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
		/* 又读回当前模式，说明候选切换不稳定，清掉 pending。 */
		pending_count = 0;
		return;
	}

	if ((pending_count == 0) || (pending_mode != mode)) {
		/* 第一次看到某个新模式，先记录为候选，不马上生效。 */
		pending_mode = mode;
		pending_count = 1;
		return;
	}

	pending_count++;
	if (pending_count < STABLE_COUNT) {
		/* 候选模式还没连续稳定到足够次数，继续等待。 */
		return;
	}

	/* 连续多次读到同一个新模式，才正式更新 current_mode 并发布事件。 */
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
		/* 同一个错误只打印一次，避免 ADC 故障时日志刷屏。 */
		if (atomic_get(&last_error) != err) {
			atomic_set(&last_error, err);
			LOG_WRN("Mode switch read failed: %d", err);
		}
		goto out_reschedule;
	}

	atomic_set(&last_error, 0);
	adc_raw_latest = raw;
	voltage_mv_latest = voltage_mv;
	/* 把毫伏值归类成 USB / 2.4G / BLE 三个逻辑档位。 */
	mode = classify_voltage(voltage_mv);

	if (IS_ENABLED(CONFIG_KBD_MODE_SWITCH_DEBUG_LOG) && first_read_done && mode == current_mode) {
		LOG_INF("Mode switch poll: mode=%s adc_raw=%d voltage=%d mV",
			mode_switch_mode_name(mode), raw, voltage_mv);
	}

	mode_switch_update_state(mode, raw, voltage_mv);

out_reschedule:
	/* 周期轮询：本次处理结束后，安排下一次采样。 */
	(void)k_work_reschedule(&poll_work, K_MSEC(CONFIG_KBD_MODE_SWITCH_SAMPLE_INTERVAL_MS));
}

int mode_switch_init(void)
{
	int err;

	if (atomic_cas(&initialized, false, true) == false) {
		return 0;
	}

	/* ADC 设备必须 ready，否则无法读取模式开关电压。 */
	if (!adc_is_ready_dt(&mode_switch_adc)) {
		LOG_ERR("Mode switch ADC is not ready");
		err = -ENODEV;
		goto out_uninit;
	}

	/* 配置 ADC channel，具体参数由 DTS channel@5 描述。 */
	err = adc_channel_setup_dt(&mode_switch_adc);
	if (err) {
		LOG_ERR("Mode switch ADC channel setup failed: %d", err);
		goto out_uninit;
	}

	/* 初始化内部状态。默认先给 USB，等第一次 ADC 读数后再校正。 */
	first_read_done = false;
	pending_count = 0;
	current_mode = MODE_SWITCH_MODE_USB;
	pending_mode = MODE_SWITCH_MODE_USB;
	adc_raw_latest = 0;
	voltage_mv_latest = 0;

	/* 启动周期轮询 work，K_NO_WAIT 表示立刻读第一次。 */
	k_work_init_delayable(&poll_work, mode_switch_poll_work_handler);
	(void)k_work_schedule(&poll_work, K_NO_WAIT);

	LOG_INF("Mode switch initialized, sample interval: %d ms",
		CONFIG_KBD_MODE_SWITCH_SAMPLE_INTERVAL_MS);

	return 0;

out_uninit:
	/* 初始化失败时允许后续再次尝试。 */
	atomic_set(&initialized, false);
	return err;
}

enum mode_switch_mode mode_switch_get_mode(void)
{
	/* 还没读到有效 ADC 前，返回安全默认值 USB。 */
	if (!first_read_done) {
		return MODE_SWITCH_MODE_USB;
	}

	return current_mode;
}

bool mode_switch_is_valid(void)
{
	/* 外部可用这个函数判断 mode_switch_get_mode() 是否已经来自真实读数。 */
	return first_read_done;
}
