#include "sample_clock.h"
#include "driver_logic.h"

static bool s_running;
static uint32_t s_previous_raw;
static uint64_t s_ticks;

board_result_t SampleClock_Capture(uint64_t *ticks,
    const volatile uint32_t *progress, uint32_t *value)
{
    uint16_t low_before;
    uint16_t low_after;
    uint16_t high;
    uint32_t raw;
    uint32_t saved;
    if ((ticks == NULL) || !s_running || ((progress != NULL) && (value == NULL))) {
        return BOARD_NOT_READY;
    }
    saved = Board_IrqSave();
    low_before = (uint16_t)TIM1->CNT;
    high = (uint16_t)TIM15->CNT;
    if (progress != NULL) {
        *value = *progress;
    }
    low_after = (uint16_t)TIM1->CNT;
    Board_IrqRestore(saved);
    if (!DriverLogic_ClockCompose(low_before, high, low_after, &raw)) {
        return BOARD_BUSY;
    }
    s_ticks += (uint32_t)(raw - s_previous_raw);
    s_previous_raw = raw;
    *ticks = s_ticks;
    __DMB();
    return BOARD_OK;
}

void SampleClock_Stop(void)
{
    uint64_t ticks;
    CLEAR_BIT(TIM2->CR1, TIM_CR1_CEN);
    if (s_running) {
        (void)SampleClock_Capture(&ticks, NULL, NULL);
    }
    CLEAR_BIT(TIM1->CR1, TIM_CR1_CEN);
    CLEAR_BIT(TIM15->CR1, TIM_CR1_CEN);
    s_running = false;
}

void SampleClock_Prepare(void)
{
    SampleClock_Stop();
    TIM1->DIER &= ~(TIM_DIER_UIE | TIM_DIER_CC1DE | TIM_DIER_CC2DE |
                    TIM_DIER_CC1IE | TIM_DIER_CC2IE);
    TIM15->DIER = 0U;
    TIM2->DIER = 0U;
    /* 下游全部禁用后才能 UG；TIM1 UG 同样会发送一次高位进位触发。 */
    TIM2->EGR = TIM_EGR_UG;
    TIM1->EGR = TIM_EGR_UG;
    TIM15->EGR = TIM_EGR_UG;
    TIM2->CNT = 0U;
    TIM1->CNT = 0U;
    TIM15->CNT = 0U;
    TIM2->SR = 0U;
    TIM1->SR = 0U;
    TIM15->SR = 0U;
    s_previous_raw = 0U;
}

void SampleClock_Start(void)
{
    SET_BIT(TIM15->CR1, TIM_CR1_CEN);
    SET_BIT(TIM1->CR1, TIM_CR1_CEN);
    SET_BIT(TIM2->CCER, TIM_CCER_CC2E);
    s_running = true;
    __DMB();
    SET_BIT(TIM2->CR1, TIM_CR1_CEN);
}

bool SampleClock_IsRunning(void)
{
    return s_running;
}

uint64_t SampleClock_CachedTicks(void)
{
    return s_ticks;
}
