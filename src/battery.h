#ifndef BATTERY_H_
#define BATTERY_H_

int battery_init(void);
int battery_get_level_percent(void);
int battery_get_voltage_mv(void);

#endif /* BATTERY_H_ */
