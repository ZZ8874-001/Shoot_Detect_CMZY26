#ifndef APP_EMITTER_PWM_H
#define APP_EMITTER_PWM_H

#include "board.h"

void EmitterPwm_Init(void);
board_result_t EmitterPwm_Configure(uint32_t period_us, uint32_t high_us);
board_result_t EmitterPwm_Enable(void);
bool EmitterPwm_IsEnabled(void);
void EmitterPwm_Disable(void);
typedef struct {
    uint32_t enabled;
    uint32_t period_us;
    uint32_t high_us;
} emitter_pwm_metrics_t;

extern volatile emitter_pwm_metrics_t s_emitter;

#endif
