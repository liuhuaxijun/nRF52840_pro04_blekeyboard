#ifndef BATTERY_H_
#define BATTERY_H_

/*
 * 电池检测公共接口。
 *
 * battery_init() 会启动周期采样任务。
 * get 函数不会主动采样，只返回最近一次有效采样缓存。
 * 如果还没有采样成功，get 函数返回 -1。
 */
int battery_init(void);
int battery_get_level_percent(void);
int battery_get_voltage_mv(void);

#endif /* BATTERY_H_ */
