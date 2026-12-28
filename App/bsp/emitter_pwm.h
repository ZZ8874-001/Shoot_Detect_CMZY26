#ifndef APP_EMITTER_PWM_H
#define APP_EMITTER_PWM_H

#include "board.h"

void EmitterPwm_Init(void);
board_result_t EmitterPwm_Configure(uint32_t period_us, uint32_t high_us);
board_result_t EmitterPwm_Enable(void);
void EmitterPwm_Disable(void);
extern volatile uint32_t s_emitter_enabled;
extern volatile uint32_t s_emitter_period_us;
extern volatile uint32_t s_emitter_high_us;

#endif
