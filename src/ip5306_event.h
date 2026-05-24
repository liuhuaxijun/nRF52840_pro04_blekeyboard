#ifndef IP5306_EVENT_H_
#define IP5306_EVENT_H_

#include <stdbool.h>
#include <stdint.h>

#include <app_event_manager.h>

/*
 * IP5306 充电/满电状态变化时发布的应用事件。
 *
 * charging/full 是解析后的业务状态；
 * reg70/reg71 是原始寄存器值，便于和芯片手册核对。
 */
struct ip5306_event {
	struct app_event_header header;
	bool charging;
	bool full;
	uint8_t reg70;
	uint8_t reg71;
};

APP_EVENT_TYPE_DECLARE(ip5306_event);

#endif /* IP5306_EVENT_H_ */
