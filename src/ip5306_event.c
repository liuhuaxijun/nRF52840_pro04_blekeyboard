#include "ip5306_event.h"

#include <zephyr/logging/log.h>

/*
 * IP5306 事件定义文件。
 *
 * ip5306.c 负责真正访问硬件：通过 I2C 读取 IP5306 的寄存器。
 * 本文件不读硬件，只告诉 CAF/App Event Manager：
 *   1. 有一种事件叫 ip5306_event；
 *   2. 这个事件里有哪些字段；
 *   3. 调试时如何把事件内容打印出来。
 *
 * 这样后续 RGB、屏幕、电源策略等模块就可以订阅这个事件，
 * 不需要每个模块都自己去读一遍 IP5306。
 */
LOG_MODULE_REGISTER(ip5306_event, LOG_LEVEL_INF);

static void ip5306_event_log(const struct app_event_header *eh)
{
	/*
	 * CAF 日志回调收到的是通用 app_event_header 指针。
	 * 因为我们知道这个事件类型就是 ip5306_event，
	 * 所以这里把 header 指针强转回完整的 struct ip5306_event。
	 */
	const struct ip5306_event *event = (const struct ip5306_event *)eh;

	/*
	 * charging/full 是解析后的布尔状态；
	 * reg70/reg71 是原始寄存器值，保留下来方便 bring-up 时核对手册。
	 */
	LOG_INF("ip5306_event: charging=%d full=%d reg70=0x%02x reg71=0x%02x",
		event->charging, event->full, event->reg70, event->reg71);
}

/*
 * APP_EVENT_TYPE_DEFINE 会把 ip5306_event 注册到 CAF 事件系统。
 *
 * 参数含义：
 *   ip5306_event      事件类型名，必须和头文件里的 APP_EVENT_TYPE_DECLARE 对应
 *   ip5306_event_log  事件日志打印函数
 *   NULL              profile/tracker 回调，这里暂时不用
 *   APP_EVENT_FLAGS_CREATE()  使用默认事件标志
 */
APP_EVENT_TYPE_DEFINE(ip5306_event,
		      ip5306_event_log,
		      NULL,
		      APP_EVENT_FLAGS_CREATE());
