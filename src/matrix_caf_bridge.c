#include <stdbool.h>
#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/init.h>
#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <caf/events/button_event.h>
#include <app_event_manager.h>

LOG_MODULE_REGISTER(matrix_caf_bridge, LOG_LEVEL_INF);

#define MATRIX_NODE DT_NODELABEL(numpad_matrix)
#define KEYMAP_NODE DT_NODELABEL(numpad_keymap)

#if !DT_NODE_HAS_STATUS(MATRIX_NODE, okay)
#error "numpad_matrix devicetree node must be enabled"
#endif

#if !DT_NODE_HAS_STATUS(KEYMAP_NODE, okay)
#error "numpad_keymap devicetree node must be enabled"
#endif

#ifndef APP_EVENT_SUBMIT
#define APP_EVENT_SUBMIT EVENT_SUBMIT
#endif

static const struct device *const matrix_dev = DEVICE_DT_GET(MATRIX_NODE);
static const struct device *const keymap_dev = DEVICE_DT_GET(KEYMAP_NODE);

static struct {
	uint16_t row;
	uint16_t col;
} matrix_coord;

static void submit_button_event(uint16_t key_id, bool pressed)
{
	struct button_event *event = new_button_event();

	event->key_id = key_id;
	event->pressed = pressed;

	APP_EVENT_SUBMIT(event);
}

static void matrix_coord_input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type == INPUT_EV_ABS) {
		if (evt->code == INPUT_ABS_X) {
			matrix_coord.col = evt->value;
		} else if (evt->code == INPUT_ABS_Y) {
			matrix_coord.row = evt->value;
		}

		return;
	}

	if (evt->type != INPUT_EV_KEY || evt->code != INPUT_BTN_TOUCH) {
		return;
	}

	if (evt->value == 1) {
		LOG_INF("matrix key pressed: coord=[%u,%u]",
			matrix_coord.row, matrix_coord.col);
	}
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

INPUT_CALLBACK_DEFINE(DEVICE_DT_GET(MATRIX_NODE), matrix_coord_input_cb, NULL);
INPUT_CALLBACK_DEFINE(DEVICE_DT_GET(KEYMAP_NODE), matrix_input_cb, NULL);

static int matrix_caf_bridge_init(void)
{
	if (!device_is_ready(matrix_dev)) {
		LOG_ERR("Matrix device is not ready");
		return -ENODEV;
	}

	if (!device_is_ready(keymap_dev)) {
		LOG_ERR("Input keymap device is not ready");
		return -ENODEV;
	}

	LOG_INF("Matrix coordinates logged over RTT and keymap events bridged to CAF");

	return 0;
}

SYS_INIT(matrix_caf_bridge_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
