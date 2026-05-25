#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <app_event_manager.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "ble_hid_transport.h"
#include "connection_manager.h"
#include "hid_report_builder.h"
#include "mode_switch_event.h"
#include "usb_hid_transport.h"

LOG_MODULE_REGISTER(connection_manager, LOG_LEVEL_INF);

static enum mode_switch_mode active_mode = MODE_SWITCH_MODE_USB;
static struct k_work_delayable mode_sync_work;

static bool ble_force_advertising_enabled(void)
{
	return IS_ENABLED(CONFIG_KBD_BLE_HID_FORCE_ADVERTISING) &&
	       IS_ENABLED(CONFIG_KBD_BLE_HID);
}

enum mode_switch_mode connection_manager_get_mode(void)
{
	return active_mode;
}

static void release_active_transport(void)
{
	if (active_mode == MODE_SWITCH_MODE_USB && IS_ENABLED(CONFIG_KBD_USB_HID)) {
		(void)usb_hid_transport_release_all();
	}

	if (active_mode == MODE_SWITCH_MODE_BLE && IS_ENABLED(CONFIG_KBD_BLE_HID)) {
		(void)ble_hid_transport_release_all();
	}

	hid_report_builder_reset();
}

static void apply_mode(enum mode_switch_mode mode)
{
	if (mode == active_mode) {
		return;
	}

	release_active_transport();

	if (active_mode == MODE_SWITCH_MODE_BLE && IS_ENABLED(CONFIG_KBD_BLE_HID)) {
		if (ble_force_advertising_enabled()) {
			LOG_INF("BLE HID remains started for force advertising");
		} else {
			(void)ble_hid_transport_stop();
		}
	}

	active_mode = mode;

	if (active_mode == MODE_SWITCH_MODE_BLE && IS_ENABLED(CONFIG_KBD_BLE_HID)) {
		(void)ble_hid_transport_start();
	}

	LOG_INF("Active HID transport: %s", mode_switch_mode_name(active_mode));
}

int connection_manager_matrix_key(uint8_t row, uint8_t col, bool pressed)
{
	switch (active_mode) {
	case MODE_SWITCH_MODE_USB:
		if (IS_ENABLED(CONFIG_KBD_USB_HID)) {
			return usb_hid_transport_matrix_key(row, col, pressed);
		}
		return -ENOTSUP;

	case MODE_SWITCH_MODE_BLE:
		if (IS_ENABLED(CONFIG_KBD_BLE_HID)) {
			return ble_hid_transport_matrix_key(row, col, pressed);
		}
		return -ENOTSUP;

	case MODE_SWITCH_MODE_24G:
		return -ENOTSUP;

	default:
		return -EINVAL;
	}
}

int connection_manager_encoder(bool clockwise)
{
	switch (active_mode) {
	case MODE_SWITCH_MODE_USB:
		if (IS_ENABLED(CONFIG_KBD_USB_HID)) {
			return usb_hid_transport_encoder(clockwise);
		}
		return -ENOTSUP;

	case MODE_SWITCH_MODE_BLE:
		if (IS_ENABLED(CONFIG_KBD_BLE_HID)) {
			return ble_hid_transport_encoder(clockwise);
		}
		return -ENOTSUP;

	case MODE_SWITCH_MODE_24G:
		return -ENOTSUP;

	default:
		return -EINVAL;
	}
}

static bool app_event_handler(const struct app_event_header *eh)
{
	if (is_mode_switch_event(eh)) {
		const struct mode_switch_event *event = cast_mode_switch_event(eh);

		apply_mode(event->mode);
		return false;
	}

	return false;
}

APP_EVENT_LISTENER(connection_manager, app_event_handler);
APP_EVENT_SUBSCRIBE(connection_manager, mode_switch_event);

static void mode_sync_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!mode_switch_is_valid()) {
		(void)k_work_reschedule(&mode_sync_work, K_MSEC(200));
		return;
	}

	apply_mode(mode_switch_get_mode());
}

static void start_forced_ble_advertising_if_enabled(void)
{
	if (!ble_force_advertising_enabled() || active_mode == MODE_SWITCH_MODE_BLE) {
		return;
	}

	LOG_WRN("BLE HID force advertising is enabled; active transport remains %s",
		mode_switch_mode_name(active_mode));
	(void)ble_hid_transport_start();
}

static int connection_manager_init(void)
{
	active_mode = mode_switch_is_valid() ?
		      mode_switch_get_mode() : MODE_SWITCH_MODE_USB;
	k_work_init_delayable(&mode_sync_work, mode_sync_work_handler);

	if (active_mode == MODE_SWITCH_MODE_BLE && IS_ENABLED(CONFIG_KBD_BLE_HID)) {
		(void)ble_hid_transport_start();
	}

	start_forced_ble_advertising_if_enabled();

	(void)k_work_schedule(&mode_sync_work, K_MSEC(500));

	LOG_INF("Connection manager initialized: active=%s",
		mode_switch_mode_name(active_mode));

	return 0;
}

SYS_INIT(connection_manager_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
