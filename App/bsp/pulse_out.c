#include "pulse_out.h"
#include "driver_logic.h"
#include "sample_clock.h"

#define PULSE_CCMR_MODE_SHIFT (TIM_CCMR1_OC2M_Pos - TIM_CCMR1_OC1M_Pos) /* OC2M 相对 OC1M 的位差 */
#define PULSE_FALL_GRACE_TICKS 1UL /* 下降比较允许在 fall 之后 1 tick 内完成 */

/* 通道状态：0=空闲，1=等待上升，2=等待下降。 */
enum { PULSE_PHASE_IDLE = 0, PULSE_PHASE_RISE = 1, PULSE_PHASE_FALL = 2 };

typedef struct {
    driver_pulse_queue_t queue;
    uint64_t rise;
    uint64_t fall;
    uint16_t fall_compare;
    volatile uint8_t phase; /* PULSE_PHASE_* */
} pulse_state_t;

typedef struct {
    pulse_state_t channels[BOARD_PULSE_CHANNELS];
    volatile uint32_t dma_errors;
    bool initialized;
} pulse_out_private_t;
static pulse_out_private_t s_pulse_private;
volatile pulse_out_metrics_t s_pulse;

static DMA_HandleTypeDef *PulseOut_Dma(uint32_t index)
{
    return (index == 0U) ? &hdma_tim1_ch1 : &hdma_tim1_ch2;
}

static uint32_t PulseOut_Interrupt(uint32_t index)
{
    return (index == 0U) ? TIM_DIER_CC1IE : TIM_DIER_CC2IE;
}

static uint32_t PulseOut_Request(uint32_t index)
{
    return (index == 0U) ? TIM_DIER_CC1DE : TIM_DIER_CC2DE;
}

static void PulseOut_Mode(uint32_t index, uint32_t mode)
{
    uint32_t shift = index * PULSE_CCMR_MODE_SHIFT;
    MODIFY_REG(TIM1->CCMR1, TIM_CCMR1_OC1M << shift, mode << shift);
}

static void PulseOut_Disarm(uint32_t index)
{
    DMA_HandleTypeDef *dma = PulseOut_Dma(index);
    TIM1->DIER &= ~(PulseOut_Interrupt(index) | PulseOut_Request(index));
    PulseOut_Mode(index, TIM_OCMODE_FORCED_INACTIVE);
    __HAL_DMA_DISABLE_IT(dma, DMA_IT_TC | DMA_IT_HT | DMA_IT_TE);
    __HAL_DMA_DISABLE(dma);
    /* 活跃期间不清 GIF，规避 ES0318 的 DMA 错误竞争。 */
    __HAL_DMA_CLEAR_FLAG(dma, __HAL_DMA_GET_TC_FLAG_INDEX(dma) |
        __HAL_DMA_GET_HT_FLAG_INDEX(dma) | __HAL_DMA_GET_TE_FLAG_INDEX(dma));
    TIM1->SR = ~((index == 0U) ? TIM_SR_CC1IF : TIM_SR_CC2IF);
    s_pulse_private.channels[index].phase = PULSE_PHASE_IDLE;
}

static void PulseOut_DmaDone(DMA_HandleTypeDef *dma)
{
    (void)dma; /* TC 只说明下降比较值装载完成，不等于输出脉冲结束。 */
}

static void PulseOut_DmaError(DMA_HandleTypeDef *dma)
{
    uint32_t index = (dma == &hdma_tim1_ch1) ? 0U : 1U;
    s_pulse_private.dma_errors |= 1UL << index;
    PulseOut_Mode(index, TIM_OCMODE_FORCED_INACTIVE);
}

void PulseOut_Init(void)
{
    uint32_t i;
    CLEAR_BIT(TIM1->CR2, TIM_CR2_CCDS | TIM_CR2_CCPC);
    CLEAR_BIT(TIM1->CCMR1, TIM_CCMR1_OC1PE | TIM_CCMR1_OC2PE);
    for (i = 0U; i < BOARD_PULSE_CHANNELS; ++i) {
        DMA_HandleTypeDef *dma = PulseOut_Dma(i);
        dma->XferCpltCallback = PulseOut_DmaDone;
        dma->XferHalfCpltCallback = NULL;
        dma->XferErrorCallback = PulseOut_DmaError;
        PulseOut_Disarm(i);
    }
    SET_BIT(TIM1->CCER, TIM_CCER_CC1E | TIM_CCER_CC2E);
    SET_BIT(TIM1->BDTR, TIM_BDTR_MOE);
    Board_PulsePinsAlternate();
    s_pulse_private.initialized = true;
}

board_result_t PulseOut_Schedule(pulse_channel_t channel, uint64_t tick_rise)
{
    uint64_t now;
    uint64_t active_fall;
    uint32_t saved;
    driver_queue_result_t result;
    pulse_state_t *state;
    if (!s_pulse_private.initialized) return BOARD_NOT_READY;
    if ((uint32_t)channel >= BOARD_PULSE_CHANNELS) {
        return BOARD_INVALID;
    }
    if (SampleClock_Capture(&now, NULL, NULL) != BOARD_OK) {
        return SampleClock_IsRunning() ? BOARD_BUSY : BOARD_NOT_READY;
    }
    saved = Board_IrqSave();
    state = &s_pulse_private.channels[channel];
    active_fall = (state->phase != PULSE_PHASE_IDLE) ? state->fall : 0U;
    if ((uint32_t)state->queue.count + ((state->phase != PULSE_PHASE_IDLE) ? 1U : 0U) >= BOARD_PULSE_DEPTH) {
        Board_IrqRestore(saved);
        ++s_pulse.dropped;
        return BOARD_FULL;
    }
    result = DriverLogic_QueuePush(&state->queue, now, tick_rise,
        BOARD_PULSE_WIDTH_TICKS, BOARD_PULSE_LEAD_TICKS,
        BOARD_PULSE_MAX_FUTURE, active_fall);
    if (result == DRIVER_QUEUE_OK) {
        uint32_t depth = state->queue.count + ((state->phase != PULSE_PHASE_IDLE) ? 1U : 0U);
        if (depth > s_pulse.queue_peak) {
            s_pulse.queue_peak = depth;
        }
        ++s_pulse.scheduled;
    }
    Board_IrqRestore(saved);
    if (result == DRIVER_QUEUE_LATE) {
        ++s_pulse.late;
        return BOARD_EXPIRED;
    }
    if (result == DRIVER_QUEUE_CONFLICT) {
        ++s_pulse.conflicts;
        return BOARD_CONFLICT;
    }
    if (result != DRIVER_QUEUE_OK) {
        ++s_pulse.dropped;
        return BOARD_INVALID;
    }
    return BOARD_OK;
}

static void PulseOut_Arm(uint32_t index, uint64_t now)
{
    pulse_state_t *state = &s_pulse_private.channels[index];
    DMA_HandleTypeDef *dma = PulseOut_Dma(index);
    volatile uint32_t *ccr = (index == 0U) ? &TIM1->CCR1 : &TIM1->CCR2;
    uint64_t rise;
    uint32_t saved;
    if ((dma->Instance->CCR & DMA_CCR_EN) != 0U) {
        return;
    }
    saved = Board_IrqSave();
    if (!DriverLogic_QueuePop(&state->queue, &rise)) {
        Board_IrqRestore(saved);
        return;
    }
    if ((rise < now) || ((rise - now) < BOARD_PULSE_LEAD_TICKS)) {
        ++s_pulse.late;
        Board_IrqRestore(saved);
        return;
    }
    state->rise = rise;
    state->fall = rise + BOARD_PULSE_WIDTH_TICKS;
    state->fall_compare = (uint16_t)state->fall;
    dma->State = HAL_DMA_STATE_READY;
    dma->Lock = HAL_UNLOCKED;
    PulseOut_Mode(index, TIM_OCMODE_FORCED_INACTIVE);
    if (HAL_DMA_Start_IT(dma, (uintptr_t)&state->fall_compare,
                         (uintptr_t)ccr, 1U) != HAL_OK) {
        ++s_pulse.errors;
        Board_IrqRestore(saved);
        return;
    }
    *ccr = (uint16_t)rise;
    TIM1->SR = ~((index == 0U) ? TIM_SR_CC1IF : TIM_SR_CC2IF);
    state->phase = PULSE_PHASE_RISE;
    PulseOut_Mode(index, TIM_OCMODE_TOGGLE);
    TIM1->DIER |= PulseOut_Request(index) | PulseOut_Interrupt(index);
    /* 软件临界区不停止硬件计数，写完后再次核对剩余裕量。 */
    if (((uint16_t)((uint16_t)rise - (uint16_t)TIM1->CNT) < BOARD_PULSE_LEAD_TICKS) ||
        ((uint16_t)((uint16_t)rise - (uint16_t)TIM1->CNT) > BOARD_PULSE_MAX_FUTURE)) {
        PulseOut_Disarm(index);
        ++s_pulse.late;
    }
    Board_IrqRestore(saved);
}

void PulseOut_Service(void)
{
    uint32_t i;
    uint64_t now;
    if (!s_pulse_private.initialized) return;
    if (!SampleClock_IsRunning()) {
        return;
    }
    if (SampleClock_Capture(&now, NULL, NULL) != BOARD_OK) {
        return;
    }
    for (i = 0U; i < BOARD_PULSE_CHANNELS; ++i) {
        pulse_state_t *state = &s_pulse_private.channels[i];
        if (((s_pulse_private.dma_errors & (1UL << i)) != 0U) ||
            ((state->phase != PULSE_PHASE_IDLE) && (now > state->fall + PULSE_FALL_GRACE_TICKS))) {
            uint32_t saved = Board_IrqSave();
            PulseOut_Disarm(i);
            state->queue.count = 0U;
            s_pulse_private.dma_errors &= ~(1UL << i);
            ++s_pulse.errors;
            Board_IrqRestore(saved);
        }
        if ((state->phase == PULSE_PHASE_IDLE) && (state->queue.count != 0U)) {
            PulseOut_Arm(i, now);
        }
    }
}

void PulseOut_CancelAll(void)
{
    uint32_t i;
    uint32_t saved;
    if (!s_pulse_private.initialized) return;
    saved = Board_IrqSave();
    for (i = 0U; i < BOARD_PULSE_CHANNELS; ++i) {
        s_pulse.dropped += s_pulse_private.channels[i].queue.count +
            ((s_pulse_private.channels[i].phase != PULSE_PHASE_IDLE) ? 1U : 0U);
        s_pulse_private.channels[i].queue.count = 0U;
        PulseOut_Disarm(i);
    }
    s_pulse_private.dma_errors = 0U;
    Board_IrqRestore(saved);
}

bool PulseOut_IsIdle(void)
{
    uint32_t saved = Board_IrqSave();
    bool idle = s_pulse_private.initialized &&
        s_pulse_private.channels[0].phase == PULSE_PHASE_IDLE && s_pulse_private.channels[0].queue.count == 0U &&
        s_pulse_private.channels[1].phase == PULSE_PHASE_IDLE && s_pulse_private.channels[1].queue.count == 0U;
    Board_IrqRestore(saved);
    return idle;
}

void PulseOut_OnCompare(uint32_t hal_active_channel)
{
    uint32_t index;
    pulse_state_t *state;
    if ((hal_active_channel != HAL_TIM_ACTIVE_CHANNEL_1) &&
        (hal_active_channel != HAL_TIM_ACTIVE_CHANNEL_2)) {
        return;
    }
    index = (hal_active_channel == HAL_TIM_ACTIVE_CHANNEL_1) ? 0U : 1U;
    state = &s_pulse_private.channels[index];
    if (state->phase == PULSE_PHASE_RISE) {
        if ((uint16_t)((uint16_t)TIM1->CNT - (uint16_t)state->rise) >= BOARD_PULSE_WIDTH_TICKS) {
            PulseOut_Disarm(index);
            s_pulse_private.dma_errors |= 1UL << index;
            return;
        }
        ++s_pulse.risen;
        state->phase = PULSE_PHASE_FALL;
    } else if (state->phase == PULSE_PHASE_FALL) {
        if (PulseOut_Dma(index)->Instance->CNDTR != 0U) {
            s_pulse_private.dma_errors |= 1UL << index;
        } else {
            ++s_pulse.completed;
        }
        PulseOut_Disarm(index);
    }
}

void HAL_TIM_OC_DelayElapsedCallback(TIM_HandleTypeDef *timer)
{
    if (timer->Instance == TIM1) {
        PulseOut_OnCompare(timer->Channel);
    }
}
