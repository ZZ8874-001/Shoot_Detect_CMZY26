#include "pulse_out.h"
#include "driver_logic.h"
#include "sample_clock.h"

#define PULSE_CCMR_MODE_SHIFT (TIM_CCMR1_OC2M_Pos - TIM_CCMR1_OC1M_Pos) /* OC2M 相对 OC1M 的位差 */
#define PULSE_FALL_GRACE_TICKS 1UL /* 下降比较允许在 fall 之后 1 tick 内完成 */

/* 通道状态：0=空闲，1=等待上升，2=等待下降。 */
enum { PULSE_PHASE_IDLE = 0, PULSE_PHASE_RISE = 1, PULSE_PHASE_FALL = 2 };

typedef struct {
    driver_pulse_queue_t queue;
    uint64_t rise;        /* 全局 tick，用于超期/统计 */
    uint64_t fall;        /* 全局 tick，用于超期/统计 */
    uint16_t local_rise;  /* 段内 16 位上升比较值 (rise-base) mod 65536 */
    uint16_t fall_compare; /* 段内 16 位下降比较值 (fall-base) mod 65536 */
    uint32_t generation;  /* 已布防脉冲所属采样时钟代次 */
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
    sample_clock_snapshot_t snapshot;
    uint64_t active_fall;
    uint32_t saved;
    driver_queue_result_t result;
    pulse_state_t *state;
    if (!s_pulse_private.initialized) return BOARD_NOT_READY;
    if ((uint32_t)channel >= BOARD_PULSE_CHANNELS) {
        return BOARD_INVALID;
    }
    if (SampleClock_CaptureSnapshot(&snapshot, NULL, NULL) != BOARD_OK) {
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
    result = DriverLogic_QueuePush(&state->queue, snapshot.ticks, tick_rise,
        BOARD_PULSE_WIDTH_TICKS, BOARD_PULSE_LEAD_TICKS,
        BOARD_PULSE_MAX_FUTURE, active_fall, snapshot.generation);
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

static board_result_t PulseOut_Preflight(const pulse_state_t *state,
                                         const sample_clock_snapshot_t *snapshot,
                                         uint64_t tick_rise)
{
    uint64_t active_fall = (state->phase != PULSE_PHASE_IDLE) ? state->fall : 0U;
    if ((uint32_t)state->queue.count + ((state->phase != PULSE_PHASE_IDLE) ? 1U : 0U) >= BOARD_PULSE_DEPTH)
        return BOARD_FULL;
    driver_pulse_queue_t copy = state->queue;
    driver_queue_result_t result = DriverLogic_QueuePush(&copy, snapshot->ticks, tick_rise,
        BOARD_PULSE_WIDTH_TICKS, BOARD_PULSE_LEAD_TICKS, BOARD_PULSE_MAX_FUTURE, active_fall,
        snapshot->generation);
    if (result == DRIVER_QUEUE_OK) return BOARD_OK;
    if (result == DRIVER_QUEUE_LATE) return BOARD_EXPIRED;
    if (result == DRIVER_QUEUE_CONFLICT) return BOARD_CONFLICT;
    if (result == DRIVER_QUEUE_FULL) return BOARD_FULL;
    return BOARD_INVALID;
}

board_result_t PulseOut_SchedulePair(uint64_t exit_tick, uint64_t center_tick,
                                     uint32_t *scheduled_mask)
{
    sample_clock_snapshot_t snapshot;
    uint64_t ticks[BOARD_PULSE_CHANNELS];
    board_result_t result[BOARD_PULSE_CHANNELS];
    board_result_t first_error = BOARD_OK;
    uint32_t mask = 0U;
    if (scheduled_mask != NULL) *scheduled_mask = 0U;
    if (!s_pulse_private.initialized) return BOARD_NOT_READY;
    ticks[PULSE_EXIT] = exit_tick;
    ticks[PULSE_CENTER] = center_tick;
    if (SampleClock_CaptureSnapshot(&snapshot, NULL, NULL) != BOARD_OK)
        return SampleClock_IsRunning() ? BOARD_BUSY : BOARD_NOT_READY;
    uint32_t saved = Board_IrqSave();
    /* 先对两路使用队列副本核验，再在同一临界区提交，避免半预约或误伤其它预约。 */
    for (uint32_t ch = 0U; ch < BOARD_PULSE_CHANNELS; ++ch)
        result[ch] = PulseOut_Preflight(&s_pulse_private.channels[ch], &snapshot, ticks[ch]);
    for (uint32_t ch = 0U; ch < BOARD_PULSE_CHANNELS; ++ch) {
        if (result[ch] != BOARD_OK) continue;
        pulse_state_t *state = &s_pulse_private.channels[ch];
        uint64_t active_fall = (state->phase != PULSE_PHASE_IDLE) ? state->fall : 0U;
        driver_queue_result_t pushed = DriverLogic_QueuePush(&state->queue, snapshot.ticks, ticks[ch],
            BOARD_PULSE_WIDTH_TICKS, BOARD_PULSE_LEAD_TICKS, BOARD_PULSE_MAX_FUTURE, active_fall,
            snapshot.generation);
        if (pushed == DRIVER_QUEUE_OK) {
            uint32_t depth = state->queue.count + ((state->phase != PULSE_PHASE_IDLE) ? 1U : 0U);
            if (depth > s_pulse.queue_peak) s_pulse.queue_peak = depth;
            ++s_pulse.scheduled;
            mask |= 1UL << ch;
        } else {
            result[ch] = (pushed == DRIVER_QUEUE_LATE) ? BOARD_EXPIRED :
                         (pushed == DRIVER_QUEUE_CONFLICT) ? BOARD_CONFLICT :
                         (pushed == DRIVER_QUEUE_FULL) ? BOARD_FULL : BOARD_INVALID;
        }
    }
    for (uint32_t ch = 0U; ch < BOARD_PULSE_CHANNELS; ++ch) {
        if (result[ch] == BOARD_OK) continue;
        if (result[ch] == BOARD_EXPIRED) ++s_pulse.late;
        else if (result[ch] == BOARD_CONFLICT) ++s_pulse.conflicts;
        else ++s_pulse.dropped;
        if (first_error == BOARD_OK) first_error = result[ch];
    }
    Board_IrqRestore(saved);
    if (scheduled_mask != NULL) *scheduled_mask = mask;
    return (mask == ((1UL << BOARD_PULSE_CHANNELS) - 1UL)) ? BOARD_OK : first_error;
}

static void PulseOut_Arm(uint32_t index, const sample_clock_snapshot_t *snapshot)
{
    pulse_state_t *state = &s_pulse_private.channels[index];
    DMA_HandleTypeDef *dma = PulseOut_Dma(index);
    volatile uint32_t *ccr = (index == 0U) ? &TIM1->CCR1 : &TIM1->CCR2;
    uint64_t rise;
    uint64_t fall;
    uint32_t generation = 0U;
    uint16_t local_rise;
    uint16_t local_fall;
    uint16_t remaining;
    uint32_t saved;
    if ((dma->Instance->CCR & DMA_CCR_EN) != 0U) {
        return;
    }
    saved = Board_IrqSave();
    if (!DriverLogic_QueuePop(&state->queue, &rise, &generation)) {
        Board_IrqRestore(saved);
        return;
    }
    /* 目标所属代次必须仍是当前硬件计数段；旧段排队事件绝不写入新段 CCR。 */
    if (generation != snapshot->generation) {
        ++s_pulse.stale;
        ++s_pulse.arm_failed;
        Board_IrqRestore(saved);
        return;
    }
    if ((rise < snapshot->ticks) || ((rise - snapshot->ticks) < BOARD_PULSE_LEAD_TICKS)) {
        ++s_pulse.late;
        ++s_pulse.arm_late;
        Board_IrqRestore(saved);
        return;
    }
    if ((rise - snapshot->ticks) > BOARD_PULSE_MAX_FUTURE) {
        ++s_pulse.arm_failed;
        Board_IrqRestore(saved);
        return;
    }
    fall = rise + BOARD_PULSE_WIDTH_TICKS;
    local_rise = (uint16_t)((rise - snapshot->base) & 0xFFFFU);
    local_fall = (uint16_t)((fall - snapshot->base) & 0xFFFFU);
    state->rise = rise;
    state->fall = fall;
    state->local_rise = local_rise;
    state->fall_compare = local_fall;
    state->generation = generation;
    dma->State = HAL_DMA_STATE_READY;
    dma->Lock = HAL_UNLOCKED;
    PulseOut_Mode(index, TIM_OCMODE_FORCED_INACTIVE);
    if (HAL_DMA_Start_IT(dma, (uintptr_t)&state->fall_compare,
                         (uintptr_t)ccr, 1U) != HAL_OK) {
        ++s_pulse.errors;
        ++s_pulse.arm_failed;
        Board_IrqRestore(saved);
        return;
    }
    *ccr = local_rise;
    TIM1->SR = ~((index == 0U) ? TIM_SR_CC1IF : TIM_SR_CC2IF);
    state->phase = PULSE_PHASE_RISE;
    PulseOut_Mode(index, TIM_OCMODE_TOGGLE);
    TIM1->DIER |= PulseOut_Request(index) | PulseOut_Interrupt(index);
    /* 软件临界区不停止硬件计数，写完后按段内计数再次核对剩余裕量。 */
    remaining = (uint16_t)(local_rise - (uint16_t)TIM1->CNT);
    if ((remaining < BOARD_PULSE_LEAD_TICKS) || (remaining > BOARD_PULSE_MAX_FUTURE)) {
        PulseOut_Disarm(index);
        ++s_pulse.late;
        ++s_pulse.arm_late;
    }
    Board_IrqRestore(saved);
}

void PulseOut_Service(void)
{
    uint32_t i;
    sample_clock_snapshot_t snapshot;
    if (!s_pulse_private.initialized) return;
    if (!SampleClock_IsRunning()) {
        return;
    }
    if (SampleClock_CaptureSnapshot(&snapshot, NULL, NULL) != BOARD_OK) {
        return;
    }
    for (i = 0U; i < BOARD_PULSE_CHANNELS; ++i) {
        pulse_state_t *state = &s_pulse_private.channels[i];
        bool stale_armed = (state->phase != PULSE_PHASE_IDLE) &&
                           (state->generation != snapshot.generation);
        bool dma_fault = (s_pulse_private.dma_errors & (1UL << i)) != 0U;
        bool expired = (state->phase != PULSE_PHASE_IDLE) &&
                       (snapshot.ticks > state->fall + PULSE_FALL_GRACE_TICKS);
        if (dma_fault || stale_armed || expired) {
            uint32_t saved = Board_IrqSave();
            PulseOut_Disarm(i);
            state->queue.count = 0U;
            s_pulse_private.dma_errors &= ~(1UL << i);
            if (stale_armed) {
                ++s_pulse.stale;
                ++s_pulse.arm_failed;
            } else if (dma_fault) {
                ++s_pulse.errors;
                ++s_pulse.dma_errors;
            } else {
                ++s_pulse.errors;
            }
            Board_IrqRestore(saved);
        }
        if ((state->phase == PULSE_PHASE_IDLE) && (state->queue.count != 0U)) {
            PulseOut_Arm(i, &snapshot);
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
        if ((uint16_t)((uint16_t)TIM1->CNT - state->local_rise) >= BOARD_PULSE_WIDTH_TICKS) {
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
