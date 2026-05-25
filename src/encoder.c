#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

#include <zephyr/device.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/init.h>
#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "connection_manager.h"
#include "encoder.h"
#include "hid_keymap.h"
#include "power_mgr.h"

/*
 * EC11 旋钮输入模块。
 *
 * 原理图中 EC11 有两类信号：
 *   1. A/B 两相旋转信号 -> 本文件通过 gpio-qdec 处理
 *   2. 按压开关 -> 接入矩阵 ROW0/COL3，由 matrix_scan.c 处理
 *
 * 所以这里不要处理“按下静音”，这里只处理“旋转音量加/减”。
 */
LOG_MODULE_REGISTER(encoder, LOG_LEVEL_INF);

/* DTS 中 rotary_encoder 节点绑定了 EC11A/EC11B 两个 GPIO。 */
#define ENCODER_NODE DT_NODELABEL(rotary_encoder)

#if !DT_NODE_HAS_STATUS(ENCODER_NODE, okay)
#error "rotary_encoder devicetree node must be enabled"
#endif

static const struct device *const encoder_dev = DEVICE_DT_GET(ENCODER_NODE);
/* 累计旋转角度只用于软件状态/调试，不影响 HID 音量事件发送。 */
static atomic_t total_degrees;

int32_t encoder_get_total_degrees(void)
{
	/* atomic_get 保证其他上下文读取累计角度时不需要额外加锁。 */
	return (int32_t)atomic_get(&total_degrees);
}

void encoder_reset_total_degrees(void)
{
	/* 清零累计角度，不会影响硬件驱动，只影响软件统计值。 */
	atomic_set(&total_degrees, 0);
}

static void encoder_input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	/* gpio-qdec 把 EC11 A/B 相解码成 INPUT_REL_DIAL 相对位移事件。 */
	if (evt->type != INPUT_EV_REL || evt->code != INPUT_REL_DIAL) {
		return;
	}

	if (evt->value == 0) {
		/* 0 表示没有有效位移，直接忽略。 */
		return;
	}

	int32_t delta_steps = evt->value;

	/* 如果实物旋转方向和预期相反，可以用 Kconfig 反转方向。 */
	if (IS_ENABLED(CONFIG_KBD_ENCODER_INVERT)) {
		delta_steps = -delta_steps;
	}

	/* 把“格数”换算成角度，方便调试日志直观看旋转量。 */
	int32_t delta_degrees =
		delta_steps * CONFIG_KBD_ENCODER_DEGREES_PER_STEP;
	int32_t accumulated =
		atomic_add(&total_degrees, delta_degrees) + delta_degrees;

	power_mgr_mark_activity();

	/* 这条日志用于确认方向、步数、角度换算是否符合实物手感。 */
	LOG_INF("encoder rotated: steps=%d degrees=%d total=%d",
		delta_steps, delta_degrees, accumulated);

	if (IS_ENABLED(CONFIG_KBD_CONNECTION_MANAGER)) {
		uint32_t steps = MIN((uint32_t)abs(delta_steps), 8U);

		/* 限制单次事件的最大步数，避免噪声瞬间刷爆 HID 队列。 */
		for (uint32_t i = 0; i < steps; i++) {
			(void)connection_manager_encoder(delta_steps > 0);
		}
	}

	if (IS_ENABLED(CONFIG_KBD_HID_KEYMAP_PRESS_LOG)) {
		/* 打印旋钮方向对应的 HID usage，便于和主机实际行为对照。 */
		hid_keymap_log_encoder(delta_steps > 0);
	}
}

/*
 * 把 encoder_input_cb 注册到 rotary_encoder 设备。
 * 之后 Zephyr input 子系统收到旋钮事件时，会自动回调本函数。
 */
INPUT_CALLBACK_DEFINE(DEVICE_DT_GET(ENCODER_NODE), encoder_input_cb, NULL);

static int encoder_init(void)
{
	if (!device_is_ready(encoder_dev)) {
		LOG_ERR("Encoder device is not ready");
		return -ENODEV;
	}

	encoder_reset_total_degrees();
	/* 初始化日志把实际引脚和步进角度打印出来，方便对照原理图。 */
	LOG_INF("Encoder initialized: EC11A=P0.10 EC11B=P1.06 degrees/step=%d%s",
		CONFIG_KBD_ENCODER_DEGREES_PER_STEP,
		IS_ENABLED(CONFIG_KBD_ENCODER_INVERT) ? " inverted" : "");

	return 0;
}

SYS_INIT(encoder_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
