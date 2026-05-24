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

/* 把 Zephyr input-keymap 事件桥接成 CAF button_event。 */
LOG_MODULE_REGISTER(matrix_caf_bridge, LOG_LEVEL_INF);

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

	if ((evt->value != 0) && (evt->value != 1)) {
		return;
	}

	submit_button_event(evt->code, evt->value != 0);
}

INPUT_CALLBACK_DEFINE(DEVICE_DT_GET(KEYMAP_NODE), matrix_input_cb, NULL);

static int matrix_caf_bridge_init(void)
{
	if (!device_is_ready(keymap_dev)) {
		LOG_ERR("Input keymap device is not ready");
		return -ENODEV;
	}

	LOG_INF("Matrix keymap events bridged to CAF");

	return 0;
}

SYS_INIT(matrix_caf_bridge_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
