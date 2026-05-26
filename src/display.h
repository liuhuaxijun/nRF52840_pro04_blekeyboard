#ifndef DISPLAY_H_
#define DISPLAY_H_

#include <stdint.h>

int keyboard_display_set_datetime(uint16_t year, uint8_t month, uint8_t day,
				  uint8_t hour, uint8_t minute, uint8_t second);
int keyboard_display_sync_unix_ms(uint64_t utc_ms, int32_t timezone_min);

#endif /* DISPLAY_H_ */
