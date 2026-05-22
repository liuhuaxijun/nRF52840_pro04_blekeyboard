#ifndef POWER_MGR_H_
#define POWER_MGR_H_

#include <stdbool.h>

void power_mgr_mark_activity(void);
bool power_mgr_is_low_power(void);

#endif /* POWER_MGR_H_ */
