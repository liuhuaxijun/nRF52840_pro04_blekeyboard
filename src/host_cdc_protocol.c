#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <app_event_manager.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_KBD_LED_EFFECT)
#include "led_effect_event.h"
#endif
#if defined(CONFIG_KBD_DISPLAY)
#include "display.h"
#endif

LOG_MODULE_REGISTER(host_cdc_protocol, LOG_LEVEL_INF);

#define CDC_UART_NODE DT_NODELABEL(cdc_acm_uart0)
#define FRAME_MAGIC_LOW 0x55
#define FRAME_MAGIC_HIGH 0xAA
#define MAX_PAYLOAD_LEN 64
#define PROTOCOL_VERSION 1
#define FW_VERSION_MAJOR 1
#define FW_VERSION_MINOR 0
#define CAP_TIME_SYNC BIT(1)
#define CAP_THEME_RGB BIT(2)
#define RESPONSE_OK 0
#define RESPONSE_UNKNOWN_TYPE 1
#define RESPONSE_INVALID_LENGTH 2
#define RESPONSE_INVALID_PARAM 3
#define RESPONSE_NOT_READY 4
#define CDC_THREAD_STACK_SIZE 2048
#define CDC_THREAD_PRIORITY 7

static const struct device *const cdc_uart = DEVICE_DT_GET(CDC_UART_NODE);

struct frame_parser {
	enum {
		FRAME_WAIT_MAGIC_LOW,
		FRAME_WAIT_MAGIC_HIGH,
		FRAME_WAIT_LEN,
		FRAME_WAIT_PAYLOAD,
	} state;
	uint8_t payload[MAX_PAYLOAD_LEN];
	uint8_t payload_len;
	uint8_t payload_pos;
};

struct rgb_value {
	uint8_t red;
	uint8_t green;
	uint8_t blue;
};

struct time_sync_value {
	uint8_t version;
	int32_t timezone_min;
	uint64_t utc_ms;
	uint32_t accuracy_ms;
};

static void parser_reset(struct frame_parser *parser)
{
	parser->state = FRAME_WAIT_MAGIC_LOW;
	parser->payload_len = 0;
	parser->payload_pos = 0;
}

static uint8_t put_varint(uint8_t *dst, uint32_t value)
{
	uint8_t len = 0;

	do {
		uint8_t byte = value & 0x7FU;

		value >>= 7;
		if (value != 0) {
			byte |= 0x80U;
		}
		dst[len++] = byte;
	} while (value != 0);

	return len;
}

static uint8_t put_field_varint(uint8_t *dst, uint8_t field, uint32_t value)
{
	uint8_t len = put_varint(dst, ((uint32_t)field << 3) | 0U);

	len += put_varint(&dst[len], value);
	return len;
}

static uint8_t put_field_message(uint8_t *dst, uint8_t field,
				 const uint8_t *body, uint8_t body_len)
{
	uint8_t len = put_varint(dst, ((uint32_t)field << 3) | 2U);

	len += put_varint(&dst[len], body_len);
	memcpy(&dst[len], body, body_len);
	return len + body_len;
}

static bool read_varint(const uint8_t *payload, size_t len,
			size_t *offset, uint32_t *value)
{
	uint32_t result = 0;
	uint8_t shift = 0;

	while ((*offset < len) && (shift < 32U)) {
		uint8_t byte = payload[(*offset)++];

		result |= (uint32_t)(byte & 0x7FU) << shift;
		if ((byte & 0x80U) == 0) {
			*value = result;
			return true;
		}
		shift += 7U;
	}

	return false;
}

static bool read_fixed32(const uint8_t *payload, size_t len,
			 size_t *offset, uint32_t *value)
{
	if ((*offset > len) || ((len - *offset) < sizeof(uint32_t))) {
		return false;
	}

	*value = ((uint32_t)payload[*offset]) |
		 ((uint32_t)payload[*offset + 1] << 8) |
		 ((uint32_t)payload[*offset + 2] << 16) |
		 ((uint32_t)payload[*offset + 3] << 24);
	*offset += sizeof(uint32_t);
	return true;
}

static bool read_fixed64(const uint8_t *payload, size_t len,
			 size_t *offset, uint64_t *value)
{
	uint64_t result = 0;

	if ((*offset > len) || ((len - *offset) < sizeof(uint64_t))) {
		return false;
	}

	for (uint8_t i = 0; i < sizeof(uint64_t); i++) {
		result |= (uint64_t)payload[*offset + i] << (8U * i);
	}

	*offset += sizeof(uint64_t);
	*value = result;
	return true;
}

static bool skip_field(const uint8_t *payload, size_t len,
		       size_t *offset, uint8_t wire_type)
{
	uint32_t length;

	if (*offset > len) {
		return false;
	}

	switch (wire_type) {
	case 0:
		return read_varint(payload, len, offset, &length);
	case 1:
		if ((len - *offset) < sizeof(uint64_t)) {
			return false;
		}
		*offset += sizeof(uint64_t);
		return true;
	case 2:
		if (!read_varint(payload, len, offset, &length) ||
		    (length > (len - *offset))) {
			return false;
		}
		*offset += length;
		return true;
	case 5:
		if ((len - *offset) < sizeof(uint32_t)) {
			return false;
		}
		*offset += sizeof(uint32_t);
		return true;
	default:
		return false;
	}
}

static int32_t decode_zigzag32(uint32_t value)
{
	return (int32_t)((value >> 1) ^ (uint32_t)(-(int32_t)(value & 1U)));
}

static bool parse_time_sync(const uint8_t *payload, size_t len,
			    struct time_sync_value *time_sync)
{
	size_t offset = 0;
	bool has_version = false;
	bool has_timezone = false;
	bool has_utc_ms = false;

	memset(time_sync, 0, sizeof(*time_sync));

	while (offset < len) {
		uint32_t tag;
		uint32_t value;
		uint8_t field;
		uint8_t wire_type;

		if (!read_varint(payload, len, &offset, &tag)) {
			return false;
		}

		field = tag >> 3;
		wire_type = tag & 0x07U;

		switch (field) {
		case 1:
			if ((wire_type != 0) ||
			    !read_varint(payload, len, &offset, &value) ||
			    (value != PROTOCOL_VERSION)) {
				return false;
			}
			time_sync->version = value;
			has_version = true;
			break;
		case 3:
			if ((wire_type != 0) ||
			    !read_varint(payload, len, &offset, &value)) {
				return false;
			}
			time_sync->timezone_min = decode_zigzag32(value);
			if ((time_sync->timezone_min < -1440) ||
			    (time_sync->timezone_min > 1440)) {
				return false;
			}
			has_timezone = true;
			break;
		case 4:
			if ((wire_type != 1) ||
			    !read_fixed64(payload, len, &offset,
					  &time_sync->utc_ms)) {
				return false;
			}
			has_utc_ms = true;
			break;
		case 5:
			if ((wire_type != 5) ||
			    !read_fixed32(payload, len, &offset,
					  &time_sync->accuracy_ms)) {
				return false;
			}
			break;
		default:
			if (!skip_field(payload, len, &offset, wire_type)) {
				return false;
			}
			break;
		}
	}

	return has_version && has_timezone && has_utc_ms;
}

static bool parse_rgb(const uint8_t *payload, size_t len,
		      struct rgb_value *rgb)
{
	size_t offset = 0;
	bool has_red = false;
	bool has_green = false;
	bool has_blue = false;

	while (offset < len) {
		uint32_t tag;
		uint32_t value;
		uint8_t field;
		uint8_t wire_type;

		if (!read_varint(payload, len, &offset, &tag)) {
			return false;
		}

		field = tag >> 3;
		wire_type = tag & 0x07U;
		if (wire_type != 0) {
			if (!skip_field(payload, len, &offset, wire_type)) {
				return false;
			}
			continue;
		}

		if (!read_varint(payload, len, &offset, &value) ||
		    (value > UINT8_MAX)) {
			return false;
		}

		switch (field) {
		case 1:
			rgb->red = value;
			has_red = true;
			break;
		case 2:
			rgb->green = value;
			has_green = true;
			break;
		case 3:
			rgb->blue = value;
			has_blue = true;
			break;
		default:
			break;
		}
	}

	return has_red && has_green && has_blue;
}

static void write_frame(const uint8_t *payload, uint8_t payload_len)
{
	uart_poll_out(cdc_uart, FRAME_MAGIC_LOW);
	uart_poll_out(cdc_uart, FRAME_MAGIC_HIGH);
	uart_poll_out(cdc_uart, payload_len);

	for (uint8_t i = 0; i < payload_len; i++) {
		uart_poll_out(cdc_uart, payload[i]);
	}
}

static void send_hello_rsp(uint32_t msg_id)
{
	uint8_t body[24];
	uint8_t payload[32];
	uint8_t body_len = 0;
	uint8_t payload_len = 0;

	body_len += put_field_varint(&body[body_len], 1, PROTOCOL_VERSION);
	body_len += put_field_varint(&body[body_len], 2, CONFIG_KBD_USB_HID_VID);
	body_len += put_field_varint(&body[body_len], 3, CONFIG_KBD_USB_HID_PID);
	body_len += put_field_varint(&body[body_len], 4, FW_VERSION_MAJOR);
	body_len += put_field_varint(&body[body_len], 5, FW_VERSION_MINOR);
	body_len += put_field_varint(&body[body_len], 6,
				     CAP_TIME_SYNC | CAP_THEME_RGB);

	payload_len += put_field_varint(&payload[payload_len], 10, msg_id);
	payload_len += put_field_message(&payload[payload_len], 2,
					 body, body_len);

	write_frame(payload, payload_len);
}

static void send_response(uint32_t msg_id, uint8_t error_code)
{
	uint8_t body[4];
	uint8_t payload[12];
	uint8_t body_len = 0;
	uint8_t payload_len = 0;

	body_len += put_field_varint(&body[body_len], 1, error_code);
	payload_len += put_field_varint(&payload[payload_len], 10, msg_id);
	payload_len += put_field_message(&payload[payload_len], 8,
					 body, body_len);

	write_frame(payload, payload_len);
}

static bool submit_theme_rgb(uint8_t red, uint8_t green, uint8_t blue)
{
#if defined(CONFIG_KBD_LED_EFFECT)
	struct theme_rgb_update_event *event = new_theme_rgb_update_event();

	event->red = red;
	event->green = green;
	event->blue = blue;
	event->brightness = CONFIG_KBD_LED_EFFECT_DEFAULT_BRIGHTNESS;
	event->save = false;
	APP_EVENT_SUBMIT(event);
	return true;
#else
	ARG_UNUSED(red);
	ARG_UNUSED(green);
	ARG_UNUSED(blue);
	return false;
#endif
}

static void handle_payload(const uint8_t *payload, uint8_t len)
{
	size_t offset = 0;
	uint32_t msg_id = 0;
	bool has_hello_req = false;
	bool has_time_sync = false;
	bool has_theme_rgb = false;
	struct rgb_value rgb = { 0 };
	struct time_sync_value time_sync = { 0 };
	uint8_t response_code = RESPONSE_UNKNOWN_TYPE;

	while (offset < len) {
		uint32_t tag;
		uint8_t field;
		uint8_t wire_type;

		if (!read_varint(payload, len, &offset, &tag)) {
			send_response(msg_id, RESPONSE_INVALID_LENGTH);
			return;
		}

		field = tag >> 3;
		wire_type = tag & 0x07U;

		if ((field == 10) && (wire_type == 0)) {
			if (!read_varint(payload, len, &offset, &msg_id)) {
				send_response(msg_id, RESPONSE_INVALID_LENGTH);
				return;
			}
			continue;
		}

		if (((field == 1) || (field == 6) || (field == 7)) &&
		    (wire_type == 2)) {
			uint32_t body_len;
			const uint8_t *body;

			if (!read_varint(payload, len, &offset, &body_len) ||
			    (body_len > (len - offset))) {
				send_response(msg_id, RESPONSE_INVALID_LENGTH);
				return;
			}

			body = &payload[offset];
			offset += body_len;

			if (field == 1) {
				has_hello_req = true;
			} else if (field == 6) {
				if (!parse_time_sync(body, body_len, &time_sync)) {
					send_response(msg_id, RESPONSE_INVALID_PARAM);
					return;
				}
				has_time_sync = true;
			} else if (!parse_rgb(body, body_len, &rgb)) {
				send_response(msg_id, RESPONSE_INVALID_PARAM);
				return;
			} else {
				has_theme_rgb = true;
			}
			continue;
		}

		if (!skip_field(payload, len, &offset, wire_type)) {
			send_response(msg_id, RESPONSE_INVALID_LENGTH);
			return;
		}
	}

	if (has_hello_req) {
		send_hello_rsp(msg_id);
		return;
	}

	if (has_theme_rgb) {
		if (submit_theme_rgb(rgb.red, rgb.green, rgb.blue)) {
			LOG_INF("Theme RGB updated: %u %u %u",
				rgb.red, rgb.green, rgb.blue);
			response_code = RESPONSE_OK;
		} else {
			response_code = RESPONSE_NOT_READY;
		}
	} else if (has_time_sync) {
		LOG_INF("Time sync received: utc_ms=%llu timezone_min=%d accuracy_ms=%u",
			(unsigned long long)time_sync.utc_ms,
			time_sync.timezone_min, time_sync.accuracy_ms);
#if defined(CONFIG_KBD_DISPLAY)
		int err = keyboard_display_sync_unix_ms(time_sync.utc_ms,
							time_sync.timezone_min);

		if (err) {
			LOG_WRN("Display time sync rejected: %d", err);
			response_code = RESPONSE_INVALID_PARAM;
		} else {
			response_code = RESPONSE_OK;
		}
#else
		response_code = RESPONSE_OK;
#endif
	}

	send_response(msg_id, response_code);
}

static void parser_feed(struct frame_parser *parser, uint8_t byte)
{
	switch (parser->state) {
	case FRAME_WAIT_MAGIC_LOW:
		if (byte == FRAME_MAGIC_LOW) {
			parser->state = FRAME_WAIT_MAGIC_HIGH;
		}
		break;
	case FRAME_WAIT_MAGIC_HIGH:
		if (byte == FRAME_MAGIC_HIGH) {
			parser->state = FRAME_WAIT_LEN;
		} else if (byte != FRAME_MAGIC_LOW) {
			parser->state = FRAME_WAIT_MAGIC_LOW;
		}
		break;
	case FRAME_WAIT_LEN:
		if (byte > MAX_PAYLOAD_LEN) {
			parser_reset(parser);
		} else {
			parser->payload_len = byte;
			parser->payload_pos = 0;
			parser->state = (byte == 0) ? FRAME_WAIT_MAGIC_LOW :
						      FRAME_WAIT_PAYLOAD;
		}
		break;
	case FRAME_WAIT_PAYLOAD:
		parser->payload[parser->payload_pos++] = byte;
		if (parser->payload_pos == parser->payload_len) {
			handle_payload(parser->payload, parser->payload_len);
			parser_reset(parser);
		}
		break;
	}
}

static void host_cdc_thread(void *arg1, void *arg2, void *arg3)
{
	struct frame_parser parser;
	bool line_state_set = false;

	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);
	ARG_UNUSED(arg3);

	parser_reset(&parser);

	if (!device_is_ready(cdc_uart)) {
		LOG_ERR("CDC ACM UART is not ready");
		return;
	}

	uart_irq_rx_enable(cdc_uart);
	LOG_INF("CDC host protocol ready");

	while (true) {
		uint32_t dtr = 0;
		uint8_t byte;

		if ((uart_line_ctrl_get(cdc_uart, UART_LINE_CTRL_DTR, &dtr) != 0) ||
		    (dtr == 0)) {
			parser_reset(&parser);

			if (line_state_set) {
				(void)uart_line_ctrl_set(cdc_uart,
							 UART_LINE_CTRL_DCD, 0);
				(void)uart_line_ctrl_set(cdc_uart,
							 UART_LINE_CTRL_DSR, 0);
				line_state_set = false;
			}

			k_sleep(K_MSEC(100));
			continue;
		}

		if (!line_state_set) {
			(void)uart_line_ctrl_set(cdc_uart, UART_LINE_CTRL_DCD, 1);
			(void)uart_line_ctrl_set(cdc_uart, UART_LINE_CTRL_DSR, 1);
			line_state_set = true;
			LOG_INF("CDC host session opened");
		}

		while (uart_poll_in(cdc_uart, &byte) == 0) {
			parser_feed(&parser, byte);
		}

		k_sleep(K_MSEC(1));
	}
}

K_THREAD_DEFINE(host_cdc_thread_id, CDC_THREAD_STACK_SIZE, host_cdc_thread,
		NULL, NULL, NULL, CDC_THREAD_PRIORITY, 0, 0);
