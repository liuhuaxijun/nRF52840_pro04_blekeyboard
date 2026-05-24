#ifndef IP5306_H_
#define IP5306_H_

#include <stdbool.h>

/*
 * IP5306 充电状态接口。
 *
 * ip5306_init() 启动 I2C 轮询和 wakeup 保活；
 * is_charging()/is_full() 返回最近一次成功轮询得到的缓存状态。
 */
int ip5306_init(void);
bool ip5306_is_charging(void);
bool ip5306_is_full(void);

#endif /* IP5306_H_ */
