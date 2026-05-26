#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/usb/udc_buf.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
#include <zephyr/usb/class/hid.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/usb/usb_ch9.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/usbd_msg.h>

#include "hid_keymap.h"
#include "hid_report_builder.h"
#include "usb_hid_transport.h"

/*
 * USB HID 传输层。
 *
 * 上游输入：
 *   matrix_scan.c -> usb_hid_transport_matrix_key()
 *   encoder.c     -> usb_hid_transport_encoder()
 *
 * 本模块职责：
 *   1. 描述 HID report 格式；
 *   2. 初始化 USB device 和 HID class；
 *   3. 把按键 report 放入队列；
 *   4. 由独立线程提交给 USB 主机。
 */
LOG_MODULE_REGISTER(usb_hid_transport, LOG_LEVEL_INF);

#define USB_HID_REPORT_QUEUE_LEN 16
#define USB_HID_THREAD_STACK_SIZE 1024
#define USB_HID_THREAD_PRIORITY 5

enum usb_hid_state_bit {
	/* HID class driver 已经准备好接收 report。 */
	USB_HID_IFACE_READY,
	/* USB VBUS 已经接入；显示层可用它作为外部供电提示。 */
	USB_HID_VBUS_PRESENT,
	/* USB 主机已经完成配置，设备处于 configured 状态。 */
	USB_HID_CONFIGURED,
};

struct usb_hid_report_msg {
	/* report 实际长度，data 按最大键盘 report 尺寸预留。 */
	uint8_t len;
	uint8_t data[HID_KEYBOARD_REPORT_SIZE];
};

static const uint8_t hid_report_desc[] = {
	/*
	 * Report ID 1: 键盘输入 report。
	 * 包含 modifier、reserved、最多 6 个普通键 usage。
	 */
	HID_USAGE_PAGE(HID_USAGE_GEN_DESKTOP),
	HID_USAGE(HID_USAGE_GEN_DESKTOP_KEYBOARD),
	HID_COLLECTION(HID_COLLECTION_APPLICATION),
		HID_REPORT_ID(HID_REPORT_ID_KEYBOARD),
		HID_USAGE_PAGE(HID_USAGE_GEN_KEYBOARD),
		HID_USAGE_MIN8(0xe0),
		HID_USAGE_MAX8(0xe7),
		HID_LOGICAL_MIN8(0),
		HID_LOGICAL_MAX8(1),
		HID_REPORT_SIZE(1),
		HID_REPORT_COUNT(8),
		HID_INPUT(0x02),
		HID_REPORT_SIZE(8),
		HID_REPORT_COUNT(1),
		HID_INPUT(0x03),
		HID_REPORT_SIZE(8),
		HID_REPORT_COUNT(6),
		HID_LOGICAL_MIN8(0),
		HID_LOGICAL_MAX8(0x65),
		HID_USAGE_PAGE(HID_USAGE_GEN_KEYBOARD),
		HID_USAGE_MIN8(0),
		HID_USAGE_MAX8(0x65),
		HID_INPUT(0x00),
	HID_END_COLLECTION,

	/*
	 * Report ID 2: Consumer Control report。
	 * 用于静音、音量加、音量减这类多媒体控制。
	 */
	HID_USAGE_PAGE(0x0c),
	HID_USAGE(0x01),
	HID_COLLECTION(HID_COLLECTION_APPLICATION),
		HID_REPORT_ID(HID_REPORT_ID_CONSUMER),
		HID_LOGICAL_MIN8(0),
		HID_LOGICAL_MAX16(0xff, 0x03),
		HID_USAGE_MIN8(0),
		HID_USAGE_MAX16(0xff, 0x03),
		HID_REPORT_SIZE(16),
		HID_REPORT_COUNT(1),
		HID_INPUT(0x00),
	HID_END_COLLECTION,
};

USBD_DEVICE_DEFINE(kbd_usbd,
		   DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)),
		   CONFIG_KBD_USB_HID_VID,
		   CONFIG_KBD_USB_HID_PID);

/* USB 字符串描述符：语言、厂商、产品名来自 Kconfig。 */
USBD_DESC_LANG_DEFINE(kbd_lang);
USBD_DESC_MANUFACTURER_DEFINE(kbd_mfr, CONFIG_KBD_USB_HID_MANUFACTURER);
USBD_DESC_PRODUCT_DEFINE(kbd_product, CONFIG_KBD_USB_HID_PRODUCT);
USBD_DESC_CONFIG_DEFINE(kbd_fs_cfg_desc, "FS Configuration");
USBD_CONFIGURATION_DEFINE(kbd_fs_config, USB_SCD_REMOTE_WAKEUP,
			  CONFIG_KBD_USB_HID_MAX_POWER_MA,
			  &kbd_fs_cfg_desc);

K_MSGQ_DEFINE(report_msgq, sizeof(struct usb_hid_report_msg),
	      USB_HID_REPORT_QUEUE_LEN, 1);
/* 确保上一帧 HID report 完成后，再提交下一帧。 */
K_SEM_DEFINE(report_done_sem, 1, 1);

static const char *const class_blocklist[] = {
	NULL,
};

static const struct device *hid_dev;
static atomic_t usb_hid_state;

bool usb_hid_transport_ready(void)
{
	/* 只有 HID interface 和 USB configuration 都 ready，才允许发送输入。 */
	return atomic_test_bit(&usb_hid_state, USB_HID_IFACE_READY) &&
	       atomic_test_bit(&usb_hid_state, USB_HID_CONFIGURED);
}

bool usb_hid_transport_vbus_present(void)
{
	return atomic_test_bit(&usb_hid_state, USB_HID_VBUS_PRESENT);
}

static int enqueue_report(const uint8_t *report, uint8_t len)
{
	struct usb_hid_report_msg msg = { 0 };

	if (!usb_hid_transport_ready()) {
		return -ENOTCONN;
	}

	/* 防止调用方把超过队列消息缓冲区的 report 塞进来。 */
	if (len > sizeof(msg.data)) {
		return -EINVAL;
	}

	msg.len = len;
	memcpy(msg.data, report, len);

	/* 输入回调不阻塞等待 USB，由 HID 线程异步消费队列。 */
	return k_msgq_put(&report_msgq, &msg, K_NO_WAIT);
}

static int enqueue_consumer_usage(uint16_t usage)
{
	uint8_t report[HID_CONSUMER_REPORT_SIZE];
	int err;

	hid_report_builder_consumer(usage, report);
	/* 先发送按下。 */
	err = enqueue_report(report, sizeof(report));
	if (err) {
		return err;
	}

	/* Consumer 控制是瞬时动作：发送按下后立刻发送释放。 */
	hid_report_builder_consumer(0, report);
	/* 再发送释放，主机才会认为这是一次完整短按。 */
	return enqueue_report(report, sizeof(report));
}

int usb_hid_transport_matrix_key(uint8_t row, uint8_t col, bool pressed)
{
	/* 第一步：把矩阵坐标转换成产品定义的 HID usage。 */
	const struct hid_keymap_entry *entry = hid_keymap_lookup(row, col);

	if (entry == NULL) {
		return -ENOENT;
	}

	if (!usb_hid_transport_ready()) {
		return -ENOTCONN;
	}

	if (entry->report == HID_KEYMAP_REPORT_KEYBOARD) {
		uint8_t report[HID_KEYBOARD_REPORT_SIZE];
		/* Keyboard report 需要维护“当前哪些键仍按下”的状态。 */
		int err = hid_report_builder_keyboard_update(entry->usage_id,
							     pressed, report);
		if (err) {
			LOG_WRN("Keyboard report update failed key=%s err=%d",
				hid_keymap_key_name(entry->key), err);
			return err;
		}

		return enqueue_report(report, sizeof(report));
	}

	if (entry->report == HID_KEYMAP_REPORT_CONSUMER) {
		/* Consumer 键按下时发送一次短按；释放事件无需再次处理。 */
		if (!pressed) {
			return 0;
		}

		return enqueue_consumer_usage(entry->usage_id);
	}

	return -ENOTSUP;
}

int usb_hid_transport_encoder(bool clockwise)
{
	/* 旋钮方向通过 hid_keymap 转换成音量加/减 usage。 */
	const struct hid_keymap_entry *entry = hid_keymap_lookup_encoder(clockwise);

	if (!usb_hid_transport_ready()) {
		return -ENOTCONN;
	}

	if (entry->report != HID_KEYMAP_REPORT_CONSUMER) {
		return -ENOTSUP;
	}

	return enqueue_consumer_usage(entry->usage_id);
}

int usb_hid_transport_release_all(void)
{
	uint8_t keyboard_report[HID_KEYBOARD_REPORT_SIZE] = {
		HID_REPORT_ID_KEYBOARD,
	};
	uint8_t consumer_report[HID_CONSUMER_REPORT_SIZE];
	int err;

	hid_report_builder_consumer(0, consumer_report);
	hid_report_builder_reset();

	if (!usb_hid_transport_ready()) {
		return -ENOTCONN;
	}

	err = enqueue_report(keyboard_report, sizeof(keyboard_report));
	if (err) {
		return err;
	}

	return enqueue_report(consumer_report, sizeof(consumer_report));
}

static void usb_hid_thread(void)
{
	while (true) {
		struct usb_hid_report_msg msg;
		int err;

		/* 没有 report 时线程睡眠；有输入时被消息队列唤醒。 */
		k_msgq_get(&report_msgq, &msg, K_FOREVER);

		if (!usb_hid_transport_ready()) {
			continue;
		}

		/* 等待上一包发送完成，避免连续提交导致 HID driver 忙。 */
		err = k_sem_take(&report_done_sem, K_MSEC(100));
		if (err) {
			LOG_WRN("Previous HID report did not complete, err=%d", err);
			k_sem_reset(&report_done_sem);
			k_sem_give(&report_done_sem);
		}

		err = hid_device_submit_report(hid_dev, msg.len, msg.data);
		if (err) {
			LOG_WRN("HID submit report failed, err=%d", err);
			k_sem_give(&report_done_sem);
		}
	}
}

K_THREAD_DEFINE(usb_hid_tid, USB_HID_THREAD_STACK_SIZE, usb_hid_thread,
		NULL, NULL, NULL, USB_HID_THREAD_PRIORITY, 0, 0);

static void hid_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);

	if (ready) {
		atomic_set_bit(&usb_hid_state, USB_HID_IFACE_READY);
		LOG_INF("HID interface ready");
	} else {
		atomic_clear_bit(&usb_hid_state, USB_HID_IFACE_READY);
		/* 接口不可用时必须清状态，避免重连后残留“按住”的键。 */
		hid_report_builder_reset();
		k_msgq_purge(&report_msgq);
		LOG_INF("HID interface not ready");
	}
}

static void hid_input_report_done(const struct device *dev,
				  const uint8_t *const report)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(report);

	/* HID driver 通知上一帧发送完成，释放发送线程的信号量。 */
	k_sem_give(&report_done_sem);
}

static int hid_get_report(const struct device *dev,
			  const uint8_t type, const uint8_t id,
			  const uint16_t len, uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(type);
	ARG_UNUSED(id);
	ARG_UNUSED(len);
	ARG_UNUSED(buf);

	/* 第一版不支持主机主动读取输入 report，返回空成功即可。 */
	return 0;
}

static int hid_set_report(const struct device *dev,
			  const uint8_t type, const uint8_t id,
			  const uint16_t len, const uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(type);
	ARG_UNUSED(id);
	ARG_UNUSED(len);
	ARG_UNUSED(buf);

	/* 第一版暂不处理 Output/Feature report，例如 Num Lock LED。 */
	return -ENOTSUP;
}

static void hid_set_idle(const struct device *dev,
			 const uint8_t id, const uint32_t duration)
{
	/* Boot keyboard idle rate 第一版不使用，但回调必须存在。 */
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	ARG_UNUSED(duration);
}

static uint32_t hid_get_idle(const struct device *dev, const uint8_t id)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);

	/* 返回 0 表示没有额外 idle 周期要求。 */
	return 0;
}

static void hid_set_protocol(const struct device *dev, const uint8_t proto)
{
	ARG_UNUSED(dev);
	LOG_INF("HID protocol=%s", proto == HID_PROTOCOL_BOOT ? "boot" : "report");
}

static const struct hid_device_ops hid_ops = {
	/* HID class driver 通过这些回调通知状态、完成发送或处理主机请求。 */
	.iface_ready = hid_iface_ready,
	.get_report = hid_get_report,
	.set_report = hid_set_report,
	.set_idle = hid_set_idle,
	.get_idle = hid_get_idle,
	.set_protocol = hid_set_protocol,
	.input_report_done = hid_input_report_done,
};

static void usb_msg_cb(struct usbd_context *const usbd_ctx,
		       const struct usbd_msg *const msg)
{
	/* USB device 栈的全局状态消息回调。 */
	switch (msg->type) {
	case USBD_MSG_CONFIGURATION:
		/* 主机完成/取消配置时，更新是否允许发送 HID 输入。 */
		if (msg->status != 0) {
			atomic_set_bit(&usb_hid_state, USB_HID_CONFIGURED);
			LOG_INF("USB configured");
		} else {
			atomic_clear_bit(&usb_hid_state, USB_HID_CONFIGURED);
			hid_report_builder_reset();
			k_msgq_purge(&report_msgq);
			LOG_INF("USB unconfigured");
		}
		break;
	case USBD_MSG_VBUS_READY:
		/* 检测到 USB 供电后启用 USBD。 */
		atomic_set_bit(&usb_hid_state, USB_HID_VBUS_PRESENT);
		if (usbd_enable(usbd_ctx)) {
			LOG_ERR("Failed to enable USBD");
		}
		break;
	case USBD_MSG_VBUS_REMOVED:
		/* USB 拔出时清空状态和队列，避免下次连接残留按键。 */
		atomic_clear(&usb_hid_state);
		hid_report_builder_reset();
		k_msgq_purge(&report_msgq);
		if (usbd_disable(usbd_ctx)) {
			LOG_ERR("Failed to disable USBD");
		}
		break;
	default:
		break;
	}
}

static int usb_hid_transport_init(void)
{
	int err;

	/* 获取 DTS 中 zephyr,hid-device 节点对应的 HID 设备。 */
	hid_dev = DEVICE_DT_GET_ONE(zephyr_hid_device);
	if (!device_is_ready(hid_dev)) {
		LOG_ERR("HID device is not ready");
		return -ENODEV;
	}

	/* 把 HID report descriptor 和回调表注册给 HID class driver。 */
	err = hid_device_register(hid_dev, hid_report_desc,
				  sizeof(hid_report_desc), &hid_ops);
	if (err) {
		LOG_ERR("Failed to register HID device, err=%d", err);
		return err;
	}

	/* 逐项添加 USB 描述符和配置。 */
	err = usbd_add_descriptor(&kbd_usbd, &kbd_lang);
	if (err) {
		LOG_ERR("Failed to add USB language descriptor, err=%d", err);
		return err;
	}

	err = usbd_add_descriptor(&kbd_usbd, &kbd_mfr);
	if (err) {
		LOG_ERR("Failed to add USB manufacturer descriptor, err=%d", err);
		return err;
	}

	err = usbd_add_descriptor(&kbd_usbd, &kbd_product);
	if (err) {
		LOG_ERR("Failed to add USB product descriptor, err=%d", err);
		return err;
	}

	err = usbd_add_configuration(&kbd_usbd, USBD_SPEED_FS, &kbd_fs_config);
	if (err) {
		LOG_ERR("Failed to add USB FS configuration, err=%d", err);
		return err;
	}

	/* 注册当前配置下所有 USB class，本工程主要是 HID class。 */
	err = usbd_register_all_classes(&kbd_usbd, USBD_SPEED_FS, 1,
					class_blocklist);
	if (err) {
		LOG_ERR("Failed to register USB classes, err=%d", err);
		return err;
	}

	if (IS_ENABLED(CONFIG_USBD_CDC_ACM_CLASS)) {
		usbd_device_set_code_triple(&kbd_usbd, USBD_SPEED_FS,
					    USB_BCC_MISCELLANEOUS, 0x02, 0x01);
	} else {
		usbd_device_set_code_triple(&kbd_usbd, USBD_SPEED_FS, 0, 0, 0);
	}
	/* 当前设备按总线供电处理，不声明 self-powered。 */
	usbd_self_powered(&kbd_usbd, false);

	/* 注册 USB 状态消息回调，例如 VBUS 插拔、配置完成。 */
	err = usbd_msg_register_cb(&kbd_usbd, usb_msg_cb);
	if (err) {
		LOG_ERR("Failed to register USB message callback, err=%d", err);
		return err;
	}

	/* 初始化 USBD 上下文。 */
	err = usbd_init(&kbd_usbd);
	if (err) {
		LOG_ERR("Failed to initialize USBD, err=%d", err);
		return err;
	}

	if (!usbd_can_detect_vbus(&kbd_usbd)) {
		/* 如果硬件/驱动不能检测 VBUS，就直接启用 USB device。 */
		err = usbd_enable(&kbd_usbd);
		if (err) {
			LOG_ERR("Failed to enable USBD, err=%d", err);
			return err;
		}
		atomic_set_bit(&usb_hid_state, USB_HID_VBUS_PRESENT);
	}

	LOG_INF("USB HID transport initialized");
	return 0;
}

/* USB HID transport 在 Zephyr APPLICATION 初始化阶段启动。 */
SYS_INIT(usb_hid_transport_init, APPLICATION,
	 CONFIG_APPLICATION_INIT_PRIORITY);
