#include <stdbool.h>
#include <errno.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/init.h>
#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <caf/events/button_event.h>
#include <app_event_manager.h>

/*
 * 矩阵按键到 CAF 的桥接模块。
 *
 * matrix_scan.c 使用原始 [row,col] 坐标直接走 HID；
 * 本文件使用 DTS 里的 input-keymap，把坐标先转成 INPUT_KEY_*，
 * 再发布成 CAF button_event，供未来其他应用模块订阅。
 */
LOG_MODULE_REGISTER(matrix_caf_bridge, LOG_LEVEL_INF);

/* numpad_keymap 是 mini_keyboard.dts 中 input-keymap 子节点。 */
#define KEYMAP_NODE DT_NODELABEL(numpad_keymap)

#if !DT_NODE_HAS_STATUS(KEYMAP_NODE, okay)
#error "numpad_keymap devicetree node must be enabled"
#endif

#ifndef APP_EVENT_SUBMIT
#define APP_EVENT_SUBMIT EVENT_SUBMIT
#endif

static const struct device *const keymap_dev = DEVICE_DT_GET(KEYMAP_NODE);

static void submit_button_event(uint16_t key_id, bool pressed)
{
	/* new_button_event() 由 CAF 生成，用来分配一个 button_event 对象。 */
	struct button_event *event = new_button_event();

	/* CAF 消费者需要逻辑 key_id，而不是原始矩阵行列坐标。 */
	event->key_id = key_id;
	event->pressed = pressed;

	APP_EVENT_SUBMIT(event);
}

static void matrix_input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type != INPUT_EV_KEY) {
		return;
	}

	/* 只处理明确的按下/释放，过滤重复值或其他特殊状态。 */
	if ((evt->value != 0) && (evt->value != 1)) {
		return;
	}

	/* evt->code 已经是 input-keymap 转换后的逻辑按键码。 */
	submit_button_event(evt->code, evt->value != 0);
}

/* 把回调注册到 keymap 设备，而不是原始矩阵设备。 */
INPUT_CALLBACK_DEFINE(DEVICE_DT_GET(KEYMAP_NODE), matrix_input_cb, NULL);

static int matrix_caf_bridge_init(void)
{
	/* keymap 设备必须 ready，否则不会产生逻辑按键码。 */
	if (!device_is_ready(keymap_dev)) {
		LOG_ERR("Input keymap device is not ready");
		return -ENODEV;
	}

	LOG_INF("Matrix keymap events bridged to CAF");

	return 0;
}

/* 在应用初始化阶段检查 keymap 设备状态。 */
SYS_INIT(matrix_caf_bridge_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
