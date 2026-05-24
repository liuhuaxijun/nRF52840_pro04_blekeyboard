#ifndef MODE_SWITCH_H_
#define MODE_SWITCH_H_

#include <stdbool.h>

/* 硬件模式开关的逻辑档位。 */
enum mode_switch_mode {
	MODE_SWITCH_MODE_USB = 0,
	MODE_SWITCH_MODE_24G,
	MODE_SWITCH_MODE_BLE,
};

int mode_switch_init(void);
const char *mode_switch_mode_name(enum mode_switch_mode mode);
enum mode_switch_mode mode_switch_get_mode(void);
bool mode_switch_is_valid(void);

#endif /* MODE_SWITCH_H_ */
