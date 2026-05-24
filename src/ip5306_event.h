#ifndef IP5306_EVENT_H_
#define IP5306_EVENT_H_

#include <stdbool.h>
#include <stdint.h>

#include <app_event_manager.h>

/* IP5306 充电/满电状态变化时发布的应用事件。 */
struct ip5306_event {
	struct app_event_header header;
	bool charging;
	bool full;
	uint8_t reg70;
	uint8_t reg71;
};

APP_EVENT_TYPE_DECLARE(ip5306_event);

#endif /* IP5306_EVENT_H_ */
