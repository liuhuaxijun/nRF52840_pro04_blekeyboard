#include <errno.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/init.h>
#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "hid_keymap.h"
#include "matrix_key_event.h"
#include "power_mgr.h"
#include "usb_hid_transport.h"

/* HID 使用的原始矩阵路径：[row,col] -> keymap -> transport。 */
LOG_MODULE_REGISTER(matrix_scan, LOG_LEVEL_INF);

#define MATRIX_NODE DT_NODELABEL(numpad_matrix)

#if !DT_NODE_HAS_STATUS(MATRIX_NODE, okay)
#error "numpad_matrix devicetree node must be enabled"
#endif

static const struct device *const matrix_dev = DEVICE_DT_GET(MATRIX_NODE);

#ifndef APP_EVENT_SUBMIT
#define APP_EVENT_SUBMIT EVENT_SUBMIT
#endif

/*
 * gpio-kbd-matrix 发送一次按键事件前，会先发送坐标：
 *   INPUT_ABS_X -> col
 *   INPUT_ABS_Y -> row
 *   INPUT_BTN_TOUCH -> pressed/released
 * 所以这里用一个小结构保存最近一次 row/col。
 */
static struct {
	uint16_t row;
	uint16_t col;
} matrix_coord;

static void matrix_coord_input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type == INPUT_EV_ABS) {
		/* gpio-kbd-matrix 会先用 ABS_X/ABS_Y 发出列号和行号。 */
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

	if ((evt->value != 0) && (evt->value != 1)) {
		return;
	}

	/* 任意按键按下/释放都算用户活动，用于退出或延后低功耗状态。 */
	power_mgr_mark_activity();

#if IS_ENABLED(CONFIG_KBD_LED_EFFECT)
	struct matrix_key_event *event = new_matrix_key_event();

	event->row = matrix_coord.row;
	event->col = matrix_coord.col;
	event->pressed = evt->value == 1;
	APP_EVENT_SUBMIT(event);
#endif

	if (IS_ENABLED(CONFIG_KBD_USB_HID)) {
		/* HID 路径直接使用原始矩阵坐标，避免依赖 Linux input code 二次转换。 */
		(void)usb_hid_transport_matrix_key(matrix_coord.row, matrix_coord.col,
						   evt->value != 0);
	}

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
