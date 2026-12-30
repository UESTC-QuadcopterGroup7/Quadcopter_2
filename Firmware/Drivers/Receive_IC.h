#ifndef __RECEIVE_IC_H
#define __RECEIVE_IC_H

#include "RC_Control.h"

/* PPM-SUM 单线输入，PA0 / AF1 / TIM2_CH1。 */
#define PPM_INPUT_PORT GPIOA
#define PPM_INPUT_PIN  GPIO_PIN_0

void IC_Init(void);
/* 沿用调试变量名，保存上次完整 PPM 帧的前四路间隔。有效性以快照为准。 */
extern volatile uint16_t PWM_IN_Wid[RC_CHANNEL_COUNT];
void IC_GetSnapshot(RC_Input_t *input);

#endif

