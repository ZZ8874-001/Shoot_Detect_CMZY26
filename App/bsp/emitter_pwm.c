#include "emitter_pwm.h"

typedef struct {
    bool configured;
} emitter_pwm_private_t;
static emitter_pwm_private_t s_emitter_private;
volatile emitter_pwm_metrics_t s_emitter;
void EmitterPwm_Init(void)
{
    s_emitter_private = (emitter_pwm_private_t){0};
    s_emitter = (emitter_pwm_metrics_t){0};
    CLEAR_BIT(TIM16->DIER, TIM_DIER_CC1DE | TIM_DIER_UDE | TIM_DIER_CC1IE | TIM_DIER_UIE);
    EmitterPwm_Disable();
}

bool EmitterPwm_IsEnabled(void)
{
    return (s_emitter.enabled != 0U) &&
           ((TIM16->CR1 & TIM_CR1_CEN) != 0U) &&
           ((TIM16->CCER & TIM_CCER_CC1E) != 0U) &&
           ((TIM16->BDTR & TIM_BDTR_MOE) != 0U) &&
           ((TIM16->CCMR1 & TIM_CCMR1_OC1M) == TIM_OCMODE_PWM1) &&
           (TIM16->ARR == s_emitter.period_us - 1U) && (TIM16->CCR1 == s_emitter.high_us);
}

void EmitterPwm_Disable(void)
{
    Board_EmitterPinLow();
    MODIFY_REG(TIM16->CCMR1, TIM_CCMR1_OC1M, TIM_OCMODE_FORCED_INACTIVE);
    CLEAR_BIT(TIM16->CR1, TIM_CR1_CEN);
    s_emitter.enabled = 0U;
}

static void EmitterPwm_Write(uint32_t period_us, uint32_t high_us)
{
    uint32_t saved = Board_IrqSave();
    /* UDIS屏蔽装载，不暂停计数；CCR影子值在自然更新边界生效。 */
    SET_BIT(TIM16->CR1, TIM_CR1_UDIS);
    TIM16->ARR = period_us - 1U;
    TIM16->CCR1 = high_us;
    __DMB();
    CLEAR_BIT(TIM16->CR1, TIM_CR1_UDIS);
    s_emitter.period_us = period_us;
    s_emitter.high_us = high_us;
    s_emitter_private.configured = true;
    Board_IrqRestore(saved);
}
board_result_t EmitterPwm_Configure(uint32_t period_us, uint32_t high_us)
{
    if ((period_us < BOARD_EMITTER_PERIOD_MIN_US) || (period_us > BOARD_EMITTER_PERIOD_MAX_US) ||
        (high_us > period_us) || (high_us > UINT16_MAX)) {
        return BOARD_INVALID;
    }
    if ((TIM16->PSC != BOARD_TIM16_PRESCALER) || ((TIM16->CR1 & TIM_CR1_ARPE) == 0U)) {
        return BOARD_NOT_READY;
    }
    EmitterPwm_Write(period_us, high_us);
    return BOARD_OK;
}

board_result_t EmitterPwm_Enable(void)
{
    uint32_t saved;
    if (!s_emitter_private.configured) {
        return BOARD_NOT_READY;
    }
    saved = Board_IrqSave();
    if ((TIM16->CR1 & TIM_CR1_CEN) == 0U) {
        /* 首次启动前装入预分频，未启用的输出仍保持低。 */
        TIM16->CCR1 = s_emitter.high_us;
        TIM16->EGR = TIM_EGR_UG;
        TIM16->SR = 0U;
        SET_BIT(TIM16->CCER, TIM_CCER_CC1E);
        SET_BIT(TIM16->BDTR, TIM_BDTR_MOE);
        Board_EmitterPinAlternate();
    } else {
        TIM16->CCR1 = s_emitter.high_us;
    }
    MODIFY_REG(TIM16->CCMR1, TIM_CCMR1_OC1M, TIM_OCMODE_PWM1);
    SET_BIT(TIM16->CCER, TIM_CCER_CC1E);
    SET_BIT(TIM16->BDTR, TIM_BDTR_MOE);
    SET_BIT(TIM16->CR1, TIM_CR1_CEN);
    s_emitter.enabled = 1U;
    Board_IrqRestore(saved);
    return BOARD_OK;
}
