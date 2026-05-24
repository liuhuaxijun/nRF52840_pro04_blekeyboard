#ifndef POWER_MGR_H_
#define POWER_MGR_H_

#include <stdbool.h>

/*
 * 应用低功耗活动接口。
 *
 * power_mgr_mark_activity()
 *   输入模块检测到按键、旋钮等用户动作时调用。
 *   它会刷新空闲计时，如果设备已经处于 low_power 状态，也会切回 active。
 *
 * power_mgr_is_low_power()
 *   查询当前应用级低功耗标志。
 *   第一阶段它只是一个状态标志，后续 RGB/屏幕/连接策略可以根据它做真正省电动作。
 */
void power_mgr_mark_activity(void);
bool power_mgr_is_low_power(void);

#endif /* POWER_MGR_H_ */
