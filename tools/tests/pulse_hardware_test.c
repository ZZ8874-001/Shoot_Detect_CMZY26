#include "pulse_out.h"
#include "sample_clock.h"
#include <assert.h>
#include <stdio.h>

TIM_TypeDef mock_tim1;
TIM_HandleTypeDef htim1;
static DMA_Channel_TypeDef dma_ch1, dma_ch2;
DMA_HandleTypeDef hdma_tim1_ch1 = {.Instance = &dma_ch1};
DMA_HandleTypeDef hdma_tim1_ch2 = {.Instance = &dma_ch2};
static uint64_t now;
void Board_PulsePinsAlternate(void) { }

bool SampleClock_IsRunning(void) { return true; }
board_result_t SampleClock_Capture(uint64_t *ticks, const volatile uint32_t *progress, uint32_t *value)
{ (void)progress; (void)value; *ticks = now; return BOARD_OK; }
board_result_t SampleClock_CaptureSnapshot(sample_clock_snapshot_t *snapshot,
    const volatile uint32_t *progress, uint32_t *value)
{
    (void)progress; (void)value;
    snapshot->ticks = now;
    snapshot->base = 0U;
    snapshot->generation = 1U;
    snapshot->local = (uint16_t)now;
    return BOARD_OK;
}
HAL_StatusTypeDef HAL_DMA_Start_IT(DMA_HandleTypeDef *dma, uintptr_t source, uintptr_t destination, uint32_t length)
{
    dma->Instance->source = source;
    dma->Instance->destination = destination;
    dma->Instance->CNDTR = length;
    dma->Instance->CCR |= DMA_CCR_EN;
    return HAL_OK;
}

static void At(uint64_t tick)
{
    now = tick;
    TIM1->CNT = (uint16_t)tick;
}

static void Match(uint32_t channel)
{
    DMA_HandleTypeDef *dma = (channel == 0U) ? &hdma_tim1_ch1 : &hdma_tim1_ch2;
    volatile uint32_t *ccr = (channel == 0U) ? &TIM1->CCR1 : &TIM1->CCR2;
    assert((uint16_t)TIM1->CNT == (uint16_t)*ccr);
    if ((dma->Instance->CCR & DMA_CCR_EN) != 0U) {
        *(volatile uint32_t *)dma->Instance->destination = *(const uint16_t *)dma->Instance->source;
        dma->Instance->CNDTR = 0U;
        CLEAR_BIT(dma->Instance->CCR, DMA_CCR_EN);
    }
    PulseOut_OnCompare((channel == 0U) ? HAL_TIM_ACTIVE_CHANNEL_1 : HAL_TIM_ACTIVE_CHANNEL_2);
}

int main(void)
{
    uint32_t i;
    PulseOut_Init();
    At(65530U);
    assert(PulseOut_Schedule(PULSE_EXIT, 65534U) == BOARD_OK);
    assert(PulseOut_Schedule(PULSE_CENTER, 65534U) == BOARD_OK);
    assert(PulseOut_Schedule(PULSE_EXIT, 65540U) == BOARD_CONFLICT);
    PulseOut_Service();
    assert(TIM1->CCR1 == 65534U && TIM1->CCR2 == 65534U);
    At(65534U); Match(0U); Match(1U);
    assert(TIM1->CCR1 == 3U && TIM1->CCR2 == 3U);
    At(65539U); Match(0U); Match(1U);
    assert(s_pulse.risen == 2U && s_pulse.completed == 2U);
    assert((TIM1->CR1 & TIM_CR1_CEN) == 0U); /* 驱动未自行操作共用时基。 */
    At(70000U);
    for (i = 0U; i < 8U; ++i)
        assert(PulseOut_Schedule(PULSE_EXIT, now + 10U + i * 10U) == BOARD_OK);
    assert(PulseOut_Schedule(PULSE_EXIT, now + 100U) == BOARD_FULL);
    PulseOut_Service();
    PulseOut_CancelAll();
    assert((TIM1->DIER & (TIM_DIER_CC1DE | TIM_DIER_CC2DE)) == 0U);
    assert(s_pulse.dropped == 9U);
    assert(PulseOut_Schedule(PULSE_EXIT, now + 2U) == BOARD_EXPIRED);
    assert(PulseOut_Schedule(PULSE_EXIT, now + 5U) == BOARD_OK);
    At(now + 4U);
    PulseOut_Service();
    assert((TIM1->DIER & TIM_DIER_CC1IE) == 0U);
    assert(s_pulse.late == 2U);
    /* 事务式双通道预约：两路独立核验，不因一路失败误伤其它预约。 */
    PulseOut_CancelAll();
    At(80000U);
    uint32_t mask = 0U;
    uint32_t before = s_pulse.scheduled;
    assert(PulseOut_SchedulePair(81010U, 81000U, &mask) == BOARD_OK && mask == 3U);
    assert(s_pulse.scheduled == before + 2U);
    PulseOut_Service();
    assert((uint16_t)TIM1->CCR1 == (uint16_t)81010U && (uint16_t)TIM1->CCR2 == (uint16_t)81000U);
    PulseOut_CancelAll();
    At(90000U);
    mask = 0U; before = s_pulse.scheduled;
    assert(PulseOut_SchedulePair(90002U, 91000U, &mask) == BOARD_EXPIRED);
    assert(mask == (1U << PULSE_CENTER) && s_pulse.scheduled == before + 1U);
    PulseOut_Service();
    assert((uint16_t)TIM1->CCR2 == (uint16_t)91000U);
    PulseOut_CancelAll();
    At(100000U);
    assert(PulseOut_Schedule(PULSE_CENTER, 100100U) == BOARD_OK);
    mask = 0U; before = s_pulse.scheduled;
    assert(PulseOut_SchedulePair(101000U, 100101U, &mask) == BOARD_CONFLICT);
    assert(mask == (1U << PULSE_EXIT) && s_pulse.scheduled == before + 1U);
    PulseOut_CancelAll();
    puts("PASS: real pulse DMA reload, simultaneous channels, pair transaction, 16-bit rollover, queue full, cancellation, late rejection");
    return 0;
}
