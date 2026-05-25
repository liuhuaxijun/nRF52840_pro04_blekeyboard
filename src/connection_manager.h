#ifndef CONNECTION_MANAGER_H_
#define CONNECTION_MANAGER_H_

#include <stdbool.h>
#include <stdint.h>

#include "mode_switch.h"

enum mode_switch_mode connection_manager_get_mode(void);
int connection_manager_matrix_key(uint8_t row, uint8_t col, bool pressed);
int connection_manager_encoder(bool clockwise);

#endif /* CONNECTION_MANAGER_H_ */
