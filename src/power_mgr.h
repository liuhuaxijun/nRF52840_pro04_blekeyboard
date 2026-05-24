#ifndef POWER_MGR_H_
#define POWER_MGR_H_

#include <stdbool.h>

/*
 * 应用低功耗活动接口。
 *
 * 输入模块检测到按键、旋钮等用户动作时调用 mark_activity()；
 * power_mgr 内部会据此刷新空闲计时，并维护 low-power 状态。
 */
void power_mgr_mark_activity(void);
bool power_mgr_is_low_power(void);

#endif /* POWER_MGR_H_ */
