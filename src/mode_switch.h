#ifndef MODE_SWITCH_H_
#define MODE_SWITCH_H_

#include <stdbool.h>

/*
 * 硬件模式开关的逻辑档位。
 *
 * 物理开关通过 ADC 电压区分档位，本枚举是软件层统一使用的结果。
 */
enum mode_switch_mode {
	MODE_SWITCH_MODE_USB = 0,
	MODE_SWITCH_MODE_24G,
	MODE_SWITCH_MODE_BLE,
};

int mode_switch_init(void);
/* 把枚举转换成便于日志/屏幕显示的字符串。 */
const char *mode_switch_mode_name(enum mode_switch_mode mode);
/* 返回当前去抖后的模式；如果尚未读到有效值，默认返回 USB。 */
enum mode_switch_mode mode_switch_get_mode(void);
/* 返回当前模式是否已经来自至少一次有效 ADC 采样。 */
bool mode_switch_is_valid(void);

#endif /* MODE_SWITCH_H_ */
