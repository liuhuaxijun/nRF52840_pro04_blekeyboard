#ifndef ENCODER_H_
#define ENCODER_H_

#include <stdint.h>

/*
 * EC11 旋钮状态接口。
 *
 * 旋钮的实时输入由 encoder.c 内部 input callback 处理；
 * 这里暴露的累计角度主要用于调试、屏幕显示或后续上位机查询。
 */
int32_t encoder_get_total_degrees(void);
void encoder_reset_total_degrees(void);

#endif /* ENCODER_H_ */
