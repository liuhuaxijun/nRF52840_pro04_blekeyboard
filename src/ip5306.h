#ifndef IP5306_H_
#define IP5306_H_

#include <stdbool.h>

/* IP5306 轮询任务维护的基础充电状态查询接口。 */
int ip5306_init(void);
bool ip5306_is_charging(void);
bool ip5306_is_full(void);

#endif /* IP5306_H_ */
