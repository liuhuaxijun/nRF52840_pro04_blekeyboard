#include <errno.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/init.h>
#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "encoder.h"
#include "hid_keymap.h"
#include "power_mgr.h"

LOG_MODULE_REGISTER(encoder, LOG_LEVEL_INF);

#define ENCODER_NODE DT_NODELABEL(rotary_encoder)

#if !DT_NODE_HAS_STATUS(ENCODER_NODE, okay)
#error "rotary_encoder devicetree node must be enabled"
#endif

static const struct device *const encoder_dev = DEVICE_DT_GET(ENCODER_NODE);
static atomic_t total_degrees;

int32_t encoder_get_total_degrees(void)
{
	return (int32_t)atomic_get(&total_degrees);
}

void encoder_reset_total_degrees(void)
{
	atomic_set(&total_degrees, 0);
}

static void encoder_input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type != INPUT_EV_REL || evt->code != INPUT_REL_DIAL) {
		return;
	}

	if (evt->value == 0) {
		return;
	}

	int32_t delta_steps = evt->value;

	if (IS_ENABLED(CONFIG_KBD_ENCODER_INVERT)) {
		delta_steps = -delta_steps;
	}

	int32_t delta_degrees =
		delta_steps * CONFIG_KBD_ENCODER_DEGREES_PER_STEP;
	int32_t accumulated =
		atomic_add(&total_degrees, delta_degrees) + delta_degrees;

	power_mgr_mark_activity();

	LOG_INF("encoder rotated: steps=%d degrees=%d total=%d",
		delta_steps, delta_degrees, accumulated);

	if (IS_ENABLED(CONFIG_KBD_HID_KEYMAP_PRESS_LOG)) {
		hid_keymap_log_encoder(delta_steps > 0);
	}
}

INPUT_CALLBACK_DEFINE(DEVICE_DT_GET(ENCODER_NODE), encoder_input_cb, NULL);

static int encoder_init(void)
{
	if (!device_is_ready(encoder_dev)) {
		LOG_ERR("Encoder device is not ready");
		return -ENODEV;
	}

	encoder_reset_total_degrees();
	LOG_INF("Encoder initialized: EC11A=P0.10 EC11B=P1.06 degrees/step=%d%s",
		CONFIG_KBD_ENCODER_DEGREES_PER_STEP,
		IS_ENABLED(CONFIG_KBD_ENCODER_INVERT) ? " inverted" : "");

	return 0;
}

SYS_INIT(encoder_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
