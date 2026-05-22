#ifndef IP5306_H_
#define IP5306_H_

#include <stdbool.h>

int ip5306_init(void);
bool ip5306_is_charging(void);
bool ip5306_is_full(void);

#endif /* IP5306_H_ */
