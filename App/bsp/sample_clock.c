#include "sample_clock.h"
#include "driver_logic.h"

typedef struct {
    bool running;
    uint32_t previous_raw;
    uint64_t ticks;
    uint64_t base;
    uint32_t generation;
    uint64_t probe_ticks;
    uint32_t probe_started_ms, probe_window_ms;
    bool probing, qualified, timed_out;
} sample_clock_state_t;
static sample_clock_state_t s_sample_clock;
volatile sample_clock_metrics_t s_clock;

board_result_t SampleClock_CaptureSnapshot(sample_clock_snapshot_t *snapshot,
    const volatile uint32_t *progress, uint32_t *value)
{
    uint16_t low_before;
    uint16_t low_after;
    uint16_t high;
    uint32_t raw;
    uint32_t saved;
    if ((snapshot == NULL) || !s_sample_clock.running || ((progress != NULL) && (value == NULL))) {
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
    s_sample_clock.ticks += (uint32_t)(raw - s_sample_clock.previous_raw);
    s_sample_clock.previous_raw = raw;
    snapshot->ticks = s_sample_clock.ticks;
    snapshot->base = s_sample_clock.base;
    snapshot->generation = s_sample_clock.generation;
    /* local 必须来自本次硬件读数，绝不能把全局 ticks 的低16位当成 CNT。 */
    snapshot->local = low_after;
    __DMB();
    return BOARD_OK;
}

board_result_t SampleClock_Capture(uint64_t *ticks,
    const volatile uint32_t *progress, uint32_t *value)
{
    sample_clock_snapshot_t snapshot;
    board_result_t result;
    if (ticks == NULL) return BOARD_NOT_READY;
    result = SampleClock_CaptureSnapshot(&snapshot, progress, value);
    if (result == BOARD_OK) *ticks = snapshot.ticks;
    return result;
}

void SampleClock_Stop(void)
{
    uint64_t ticks;
    CLEAR_BIT(TIM2->CR1, TIM_CR1_CEN);
    if (s_sample_clock.running) {
        (void)SampleClock_Capture(&ticks, NULL, NULL);
    }
    CLEAR_BIT(TIM1->CR1, TIM_CR1_CEN);
    CLEAR_BIT(TIM15->CR1, TIM_CR1_CEN);
    s_sample_clock.running = false;
}

void SampleClock_Prepare(void)
{
    uint32_t saved;
    SampleClock_Stop();
    saved = Board_IrqSave();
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
    /* 硬件计数已清零：此刻的全局累计值就是本段基数 B，所有局部目标按 (target-B) 取模。 */
    s_sample_clock.base = s_sample_clock.ticks;
    ++s_sample_clock.generation;
    if (s_sample_clock.generation == 0U) s_sample_clock.generation = 1U;
    s_sample_clock.previous_raw = 0U;
    __DMB();
    Board_IrqRestore(saved);
}

void SampleClock_Start(void)
{
    SET_BIT(TIM15->CR1, TIM_CR1_CEN);
    SET_BIT(TIM1->CR1, TIM_CR1_CEN);
    SET_BIT(TIM2->CCER, TIM_CCER_CC2E);
    s_sample_clock.running = true;
    __DMB();
    SET_BIT(TIM2->CR1, TIM_CR1_CEN);
}

bool SampleClock_IsRunning(void)
{
    return s_sample_clock.running;
}

uint64_t SampleClock_CachedTicks(void)
{
    return s_sample_clock.ticks;
}

uint64_t SampleClock_BaseTicks(void)
{
    return s_sample_clock.base;
}

uint32_t SampleClock_Generation(void)
{
    return s_sample_clock.generation;
}

void SampleClock_Invalidate(void)
{
    s_sample_clock.qualified = false;
    s_sample_clock.probing = false;
    s_clock.probe_state = SAMPLE_CLOCK_PROBE_IDLE;
}

bool SampleClock_IsQualified(void) { return s_sample_clock.qualified; }

board_result_t SampleClock_ProbeRequest(void)
{
    if (s_sample_clock.running) return BOARD_BUSY;
    SampleClock_Prepare();
    s_sample_clock.probe_started_ms = HAL_GetTick();
    s_sample_clock.probe_window_ms = HAL_GetTick();
    s_sample_clock.probe_ticks = s_sample_clock.ticks;
    s_sample_clock.probing = true;
    s_sample_clock.qualified = s_sample_clock.timed_out = false;
    s_clock.consecutive = s_clock.probe_ticks = s_clock.probe_ms = 0U;
    s_clock.probe_state = SAMPLE_CLOCK_PROBE_RUNNING;
    SampleClock_Start();
    return BOARD_OK;
}

board_result_t SampleClock_ProbePoll(void)
{
    uint32_t now = HAL_GetTick();
    uint32_t duration = now - s_sample_clock.probe_window_ms;
    uint64_t ticks;
    if (s_sample_clock.qualified) return BOARD_OK;
    if (!s_sample_clock.probing) return BOARD_NOT_READY;
    s_clock.elapsed_ms = now - s_sample_clock.probe_started_ms;
    if ((duration >= BOARD_CLOCK_PROBE_MS) && (SampleClock_Capture(&ticks, NULL, NULL) == BOARD_OK)) {
        uint64_t count = ticks - s_sample_clock.probe_ticks;
        uint64_t expected = (uint64_t)duration * BOARD_SAMPLE_PER_MS;
        s_clock.probe_ticks = (uint32_t)count;
        s_clock.probe_ms = duration;
        if ((count >= expected * BOARD_RATE_MIN_PERCENT / BOARD_RATE_PERCENT_BASE) &&
            (count <= expected * BOARD_RATE_MAX_PERCENT / BOARD_RATE_PERCENT_BASE)) ++s_clock.consecutive;
        else s_clock.consecutive = 0U;
        s_sample_clock.probe_window_ms = now;
        s_sample_clock.probe_ticks = ticks;
        if (s_clock.consecutive >= BOARD_CLOCK_PROBE_WINDOWS) {
            SampleClock_Stop();
            s_sample_clock.probing = false;
            s_sample_clock.qualified = true;
            s_clock.probe_state = SAMPLE_CLOCK_PROBE_QUALIFIED;
            return BOARD_OK;
        }
    } else if (duration >= BOARD_CLOCK_PROBE_MS * BOARD_CLOCK_PROBE_WINDOWS) s_clock.consecutive = 0U;
    if (!s_sample_clock.timed_out && (s_clock.elapsed_ms >= BOARD_CLOCK_TIMEOUT_MS)) {
        s_sample_clock.timed_out = true;
        ++s_clock.timeouts;
        s_clock.probe_state = SAMPLE_CLOCK_PROBE_TIMEOUT;
    }
    return s_sample_clock.timed_out ? BOARD_ERROR : BOARD_BUSY;
}
