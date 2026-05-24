#include <errno.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/init.h>
#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "hid_keymap.h"
#include "power_mgr.h"

LOG_MODULE_REGISTER(matrix_scan, LOG_LEVEL_INF);

#define MATRIX_NODE DT_NODELABEL(numpad_matrix)

#if !DT_NODE_HAS_STATUS(MATRIX_NODE, okay)
#error "numpad_matrix devicetree node must be enabled"
#endif

static const struct device *const matrix_dev = DEVICE_DT_GET(MATRIX_NODE);

static struct {
	uint16_t row;
	uint16_t col;
} matrix_coord;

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

	power_mgr_mark_activity();

	if (evt->value == 1) {
		/* LOG_INF("matrix key pressed: coord=[%u,%u]",
		 *	matrix_coord.row, matrix_coord.col);
		 */

		if (IS_ENABLED(CONFIG_KBD_HID_KEYMAP_PRESS_LOG)) {
			hid_keymap_log_key_press(matrix_coord.row, matrix_coord.col);
		}
	}
}

INPUT_CALLBACK_DEFINE(DEVICE_DT_GET(MATRIX_NODE), matrix_coord_input_cb, NULL);

static int matrix_scan_init(void)
{
	if (!device_is_ready(matrix_dev)) {
		LOG_ERR("Matrix device is not ready");
		return -ENODEV;
	}

	LOG_INF("Matrix coordinates logged over RTT");

	return 0;
}

SYS_INIT(matrix_scan_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
