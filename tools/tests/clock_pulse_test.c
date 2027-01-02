#include "pulse_out.h"
#include "sample_clock.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

TIM_TypeDef mock_tim1, mock_tim2, mock_tim15, mock_tim16;
ADC_TypeDef mock_adc;
DMA_Channel_TypeDef mock_dma;
DAC_TypeDef mock_dac;
COMP_TypeDef mock_comp, mock_opamp;
DWT_Type mock_dwt;
RCC_TypeDef mock_rcc;
PWR_TypeDef mock_pwr;
SYSCFG_TypeDef mock_syscfg;
GPIO_TypeDef mock_gpioa;
CAN_TypeDef mock_can;
static DMA_Channel_TypeDef dma_ch1, dma_ch2;
DMA_HandleTypeDef hdma_tim1_ch1 = {.Instance = &dma_ch1};
DMA_HandleTypeDef hdma_tim1_ch2 = {.Instance = &dma_ch2};
static uint32_t now_ms;
static bool dma_start_fails;
static uint64_t simulated_ticks;
static uint64_t rise_at[BOARD_PULSE_CHANNELS], fall_at[BOARD_PULSE_CHANNELS];
static bool output_level[BOARD_PULSE_CHANNELS];

uint32_t HAL_GetTick(void) { return now_ms; }
void Board_PulsePinsAlternate(void) { }
HAL_StatusTypeDef HAL_DMA_Start_IT(DMA_HandleTypeDef *dma, uintptr_t source,
                                   uintptr_t destination, uint32_t length)
{
    if (dma_start_fails) return HAL_ERROR;
    dma->Instance->source = source;
    dma->Instance->destination = destination;
    dma->Instance->CNDTR = length;
    dma->Instance->CCR |= DMA_CCR_EN;
    return HAL_OK;
}

static void SetRaw(uint32_t raw)
{
    TIM1->CNT = (uint16_t)raw;
    TIM15->CNT = (uint16_t)(raw >> 16);
}

static void Capture(uint64_t expected_ticks, sample_clock_snapshot_t *snapshot)
{
    sample_clock_snapshot_t local;
    assert(SampleClock_CaptureSnapshot(&local, NULL, NULL) == BOARD_OK);
    assert(local.ticks == expected_ticks);
    assert(local.local == (uint16_t)(local.ticks - local.base));
    if (snapshot != NULL) *snapshot = local;
}

/* 探测：10 ms/CNT=1000、20 ms/CNT=2000 两个窗口合格后累计 tick=2000。 */
static void TestProbeAndPlanCase(void)
{
    sample_clock_snapshot_t snapshot;
    now_ms = 0U;
    SetRaw(0U);
    assert(SampleClock_ProbeRequest() == BOARD_OK);
    now_ms = 10U;
    SetRaw(1000U);
    assert(SampleClock_ProbePoll() == BOARD_BUSY);
    assert(s_clock.consecutive == 1U);
    now_ms = 20U;
    SetRaw(2000U);
    assert(SampleClock_ProbePoll() == BOARD_OK);
    assert(!SampleClock_IsRunning() && SampleClock_IsQualified());
    assert(SampleClock_CachedTicks() == 2000U);
    uint32_t old_generation = SampleClock_Generation();
    SampleClock_Prepare();
    assert(SampleClock_BaseTicks() == 2000U);
    assert(SampleClock_Generation() == old_generation + 1U);
    SampleClock_Start();
    SetRaw(100U);
    Capture(2100U, &snapshot);
    assert(snapshot.base == 2000U && snapshot.local == 100U);
    assert(snapshot.generation == SampleClock_Generation());
    PulseOut_Init();
    assert(PulseOut_Schedule(PULSE_CENTER, 5100U) == BOARD_OK);
    PulseOut_Service();
    assert(TIM1->CCR2 == 3100U);
    assert((TIM1->DIER & TIM_DIER_CC2DE) != 0U && (TIM1->DIER & TIM_DIER_CC2IE) != 0U);
    assert((hdma_tim1_ch2.Instance->CCR & DMA_CCR_EN) != 0U);
    assert(hdma_tim1_ch2.Instance->CNDTR == 1U);
    assert(hdma_tim1_ch2.Instance->destination == (uintptr_t)&TIM1->CCR2);
    assert(*(const uint16_t *)(uintptr_t)hdma_tim1_ch2.Instance->source == 3105U);
    /* 实际比较：上升沿 3100（段内），下降比较 3105。 */
    TIM1->CNT = 3100U;
    PulseOut_OnCompare(HAL_TIM_ACTIVE_CHANNEL_2);
    assert(s_pulse.risen == 1U);
    *(volatile uint32_t *)(uintptr_t)hdma_tim1_ch2.Instance->destination =
        *(const uint16_t *)(uintptr_t)hdma_tim1_ch2.Instance->source;
    hdma_tim1_ch2.Instance->CNDTR = 0U;
    CLEAR_BIT(hdma_tim1_ch2.Instance->CCR, DMA_CCR_EN);
    TIM1->CNT = 3105U;
    PulseOut_OnCompare(HAL_TIM_ACTIVE_CHANNEL_2);
    assert(s_pulse.completed == 1U);
    assert(s_pulse.scheduled == 1U && s_pulse.arm_failed == 0U && s_pulse.arm_late == 0U);
}

static void PrepareBase(uint64_t base)
{
    sample_clock_snapshot_t snapshot;
    SampleClock_Prepare();
    SampleClock_Start();
    if (base == 65536U) {
        /* 低位 0/65535 的快照被拒绝；用两段有效计数累加到精确 65536。 */
        SetRaw(60000U);
        Capture(60000U, &snapshot);
        SampleClock_Prepare();
        SampleClock_Start();
        SetRaw(5536U);
        Capture(65536U, &snapshot);
        SampleClock_Prepare();
    } else if (base != 0U) {
        assert(base <= 0xFFFFFFFEULL && (uint16_t)base != 0U && (uint16_t)base != 0xFFFFU);
        SetRaw((uint32_t)base);
        Capture(base, &snapshot);
        SampleClock_Prepare();
    }
    SampleClock_Start();
    assert(SampleClock_BaseTicks() == base);
}

/* 逐个100 kHz时钟推进真实计数、比较、DMA和ISR，不把CNT直接跳到期望CCR。 */
static void StepCompare(uint32_t ticks)
{
    for (uint32_t i = 0U; i < ticks; ++i) {
        ++simulated_ticks;
        now_ms = (uint32_t)(simulated_ticks / BOARD_SAMPLE_PER_MS);
        assert((TIM1->CR1 & TIM_CR1_CEN) != 0U);
        TIM1->CNT = (uint16_t)(TIM1->CNT + 1U);
        if (TIM1->CNT == 0U) TIM15->CNT = (uint16_t)(TIM15->CNT + 1U);
        for (uint32_t ch = 0U; ch < BOARD_PULSE_CHANNELS; ++ch) {
            uint32_t shift = ch * (TIM_CCMR1_OC2M_Pos - TIM_CCMR1_OC1M_Pos);
            uint32_t mode = (TIM1->CCMR1 >> shift) & TIM_CCMR1_OC1M;
            volatile uint32_t *ccr = ch == PULSE_EXIT ? &TIM1->CCR1 : &TIM1->CCR2;
            DMA_HandleTypeDef *dma = ch == PULSE_EXIT ? &hdma_tim1_ch1 : &hdma_tim1_ch2;
            uint32_t ie = ch == PULSE_EXIT ? TIM_DIER_CC1IE : TIM_DIER_CC2IE;
            uint32_t de = ch == PULSE_EXIT ? TIM_DIER_CC1DE : TIM_DIER_CC2DE;
            if (TIM1->CNT != (uint16_t)*ccr) continue;
            if (mode == TIM_OCMODE_TOGGLE && (TIM1->BDTR & TIM_BDTR_MOE) != 0U &&
                (TIM1->CCER & (ch == PULSE_EXIT ? TIM_CCER_CC1E : TIM_CCER_CC2E)) != 0U) {
                output_level[ch] = !output_level[ch];
                if (output_level[ch]) rise_at[ch] = simulated_ticks;
                else fall_at[ch] = simulated_ticks;
            }
            if ((TIM1->DIER & de) != 0U && (dma->Instance->CCR & DMA_CCR_EN) != 0U) {
                *(volatile uint32_t *)(uintptr_t)dma->Instance->destination =
                    *(const uint16_t *)(uintptr_t)dma->Instance->source;
                dma->Instance->CNDTR = 0U;
                CLEAR_BIT(dma->Instance->CCR, DMA_CCR_EN);
            }
            if ((TIM1->DIER & ie) != 0U)
                PulseOut_OnCompare(ch == PULSE_EXIT ? HAL_TIM_ACTIVE_CHANNEL_1 : HAL_TIM_ACTIVE_CHANNEL_2);
        }
        PulseOut_Service();
    }
}

static void TestPhysicalDelay(uint64_t base, uint32_t raw)
{
    sample_clock_snapshot_t snapshot;
    PrepareBase(base);
    PulseOut_Init();
    SetRaw(raw);
    Capture(base + raw, &snapshot);
    uint32_t mask = 0U;
    assert(PulseOut_SchedulePair(snapshot.ticks + 3100U, snapshot.ticks + 3000U, &mask) == BOARD_OK);
    assert(mask == 3U);
    PulseOut_Service();
    StepCompare(3105U);
    assert(rise_at[PULSE_CENTER] == 3000U && rise_at[PULSE_EXIT] == 3100U);
    for (uint32_t ch = 0U; ch < BOARD_PULSE_CHANNELS; ++ch) {
        assert(fall_at[ch] - rise_at[ch] == BOARD_PULSE_WIDTH_TICKS);
        assert(!output_level[ch]);
    }
    assert(PulseOut_IsIdle() && s_pulse.risen == 2U && s_pulse.completed == 2U);
    assert(s_pulse.arm_failed == 0U && s_pulse.arm_late == 0U && s_pulse.errors == 0U);
    printf("EDGE: base=%llu center=30000us exit=31000us width=50us\n", (unsigned long long)base);
}

static void TestBase(uint64_t base)
{
    sample_clock_snapshot_t snapshot;
    PrepareBase(base);
    PulseOut_Init();
    SetRaw(100U);
    Capture(base + 100U, &snapshot);
    assert(snapshot.base == base && snapshot.local == 100U);
    assert(PulseOut_Schedule(PULSE_CENTER, snapshot.ticks + 3000U) == BOARD_OK);
    PulseOut_Service();
    assert(TIM1->CCR2 == 3100U);
    assert(*(const uint16_t *)(uintptr_t)hdma_tim1_ch2.Instance->source == 3105U);
    assert((TIM1->DIER & TIM_DIER_CC2DE) != 0U);
}

static void TestWrap(uint64_t base)
{
    sample_clock_snapshot_t snapshot;
    PrepareBase(base);
    PulseOut_Init();
    SetRaw(65530U);
    Capture(base + 65530U, &snapshot);
    assert(snapshot.local == 65530U);
    assert(PulseOut_Schedule(PULSE_CENTER, snapshot.ticks + 10U) == BOARD_OK);
    PulseOut_Service();
    assert(TIM1->CCR2 == 4U);
    assert(*(const uint16_t *)(uintptr_t)hdma_tim1_ch2.Instance->source == 9U);
    assert((TIM1->DIER & TIM_DIER_CC2DE) != 0U);
    TIM1->CNT = 4U;
    PulseOut_OnCompare(HAL_TIM_ACTIVE_CHANNEL_2);
    *(volatile uint32_t *)(uintptr_t)hdma_tim1_ch2.Instance->destination =
        *(const uint16_t *)(uintptr_t)hdma_tim1_ch2.Instance->source;
    hdma_tim1_ch2.Instance->CNDTR = 0U;
    CLEAR_BIT(hdma_tim1_ch2.Instance->CCR, DMA_CCR_EN);
    TIM1->CNT = 9U;
    PulseOut_OnCompare(HAL_TIM_ACTIVE_CHANNEL_2);
    assert(s_pulse.risen == 1U && s_pulse.completed == 1U && s_pulse.stale == 0U);
}

/* 切段时仍有排队事件：旧代次事件在布防时被拒绝，新代次事件按新基数换算。 */
static void TestQueueAcrossPrepare(void)
{
    sample_clock_snapshot_t snapshot;
    SampleClock_Prepare();
    SampleClock_Start();
    SetRaw(2000U);
    Capture(2000U, &snapshot);
    SampleClock_Prepare();
    SampleClock_Start();
    PulseOut_Init();
    SetRaw(100U);
    Capture(2100U, &snapshot);
    assert(snapshot.local == 100U);
    assert(PulseOut_Schedule(PULSE_CENTER, 2600U) == BOARD_OK);
    SampleClock_Prepare(); /* 旧排队事件仍未布防 */
    SampleClock_Start();
    SetRaw(50U);
    Capture(2150U, &snapshot);
    assert(snapshot.base == 2100U && snapshot.local == 50U);
    assert(PulseOut_Schedule(PULSE_CENTER, 5150U) == BOARD_OK);
    PulseOut_Service(); /* 弹出一条旧代次事件，拒绝，不写 CCR */
    assert(s_pulse.stale == 1U && s_pulse.arm_failed == 1U);
    assert((TIM1->DIER & TIM_DIER_CC2DE) == 0U);
    PulseOut_Service(); /* 写入当前代次局部比较值 */
    assert(TIM1->CCR2 == 3050U);
    assert(*(const uint16_t *)(uintptr_t)hdma_tim1_ch2.Instance->source == 3055U);
    assert((TIM1->DIER & TIM_DIER_CC2DE) != 0U);
    assert(TIM1->CCR2 != 500U); /* 旧目标 2600-2100=500 不得进入 CCR */
}

/* 已布防脉冲跨 Prepare 必须撤销并计入代次失效。 */
static void TestArmedAcrossPrepare(void)
{
    sample_clock_snapshot_t snapshot;
    SampleClock_Prepare();
    SampleClock_Start();
    PulseOut_Init();
    SetRaw(100U);
    Capture(100U, &snapshot);
    assert(PulseOut_Schedule(PULSE_CENTER, 500U) == BOARD_OK);
    PulseOut_Service();
    assert(TIM1->CCR2 == 500U && !PulseOut_IsIdle());
    SampleClock_Prepare();
    SampleClock_Start();
    SetRaw(20U);
    Capture(120U, &snapshot);
    PulseOut_Service();
    assert(s_pulse.stale == 1U && s_pulse.arm_failed == 1U && s_pulse.completed == 0U);
    assert((TIM1->DIER & (TIM_DIER_CC2DE | TIM_DIER_CC2IE)) == 0U);
    assert(PulseOut_IsIdle());
}

static void TestArmFailure(void)
{
    sample_clock_snapshot_t snapshot;
    SampleClock_Prepare();
    SampleClock_Start();
    PulseOut_Init();
    SetRaw(100U);
    Capture(100U, &snapshot);
    dma_start_fails = true;
    assert(PulseOut_Schedule(PULSE_CENTER, 500U) == BOARD_OK);
    PulseOut_Service();
    assert(s_pulse.arm_failed == 1U && s_pulse.errors == 1U);
    assert((hdma_tim1_ch2.Instance->CCR & DMA_CCR_EN) == 0U);
    assert((TIM1->DIER & TIM_DIER_CC2DE) == 0U);
}

int main(int argc, char **argv)
{
    const char *scenario = (argc > 1) ? argv[1] : "probe";
    if (!strcmp(scenario, "probe")) TestProbeAndPlanCase();
    else if (!strcmp(scenario, "base0")) TestBase(0U);
    else if (!strcmp(scenario, "base2000")) TestBase(2000U);
    else if (!strcmp(scenario, "base4001")) TestBase(4001U);
    else if (!strcmp(scenario, "base65536")) TestBase(65536U);
    else if (!strcmp(scenario, "base100000")) TestBase(100000U);
    else if (!strcmp(scenario, "physical0")) TestPhysicalDelay(0U, 100U);
    else if (!strcmp(scenario, "physical2000")) TestPhysicalDelay(2000U, 100U);
    else if (!strcmp(scenario, "physical100000")) TestPhysicalDelay(100000U, 100U);
    else if (!strcmp(scenario, "physical_wrap")) TestPhysicalDelay(100000U, 65000U);
    else if (!strcmp(scenario, "wrap")) TestWrap(100000U);
    else if (!strcmp(scenario, "queue_switch")) TestQueueAcrossPrepare();
    else if (!strcmp(scenario, "armed_switch")) TestArmedAcrossPrepare();
    else if (!strcmp(scenario, "arm_fail")) TestArmFailure();
    else { fprintf(stderr, "unknown scenario %s\n", scenario); return 2; }
    printf("PASS: real SampleClock+PulseOut segment-local conversion %s\n", scenario);
    return 0;
}
