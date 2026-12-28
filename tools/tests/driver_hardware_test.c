#include "adc_stream.h"
#include "analog_out.h"
#include "emitter_pwm.h"
#include "sample_clock.h"
#include <assert.h>
#include <stdio.h>

TIM_TypeDef mock_tim1, mock_tim2, mock_tim15, mock_tim16;
ADC_TypeDef mock_adc;
DMA_Channel_TypeDef mock_dma;
DAC_TypeDef mock_dac;
COMP_TypeDef mock_comp;
DWT_Type mock_dwt;
ADC_HandleTypeDef hadc1 = {.Instance = ADC1};
DMA_HandleTypeDef hdma_adc1 = {.Instance = &mock_dma};
CAN_HandleTypeDef hcan1;
COMP_HandleTypeDef hcomp2;
DAC_HandleTypeDef hdac1;
OPAMP_HandleTypeDef hopamp1;
TIM_HandleTypeDef htim1, htim2, htim15, htim16;
DMA_HandleTypeDef hdma_tim1_ch1, hdma_tim1_ch2;

static uint32_t mock_ms;
static uint32_t mock_channel = 8U;
static volatile uint16_t *mock_buffer;
static uint32_t mock_written;
static uint32_t mock_dma_starts;
static uint32_t mock_pulse_cancels;
static uint32_t mock_dac_code;
static uint32_t mock_dac_starts;
static uint32_t mock_opamp_starts;
static uint32_t mock_timer_access_target;
static uint32_t mock_timer_access_count;
static bool mock_timer_edge_injected;

TIM_TypeDef *Mock_Timer1Access(void)
{
    if ((mock_timer_access_target != 0U) &&
        (++mock_timer_access_count == mock_timer_access_target)) {
        /* 模拟快照的两次 CNT 读取之间到来一个正常硬件触发，DMA 仍在途。 */
        ++mock_tim1.CNT;
        mock_timer_access_target = 0U;
        mock_timer_edge_injected = true;
    }
    return &mock_tim1;
}

uint32_t HAL_GetTick(void) { return mock_ms; }
uint32_t Board_CheckConfiguration(void) { return 0U; }
void PulseOut_CancelAll(void) { ++mock_pulse_cancels; }
void Board_EmergencyOutputsLow(void) { }
HAL_StatusTypeDef HAL_OPAMP_Start(OPAMP_HandleTypeDef *opamp)
{ (void)opamp; assert(mock_opamp_starts++ == 0U); return HAL_OK; }
HAL_StatusTypeDef HAL_ADC_Init(ADC_HandleTypeDef *adc)
{ assert((adc->Instance->CR & ADC_CR_ADEN) == 0U); return HAL_OK; }
HAL_StatusTypeDef HAL_ADC_ConfigChannel(ADC_HandleTypeDef *adc, ADC_ChannelConfTypeDef *config)
{ assert((adc->Instance->CR & ADC_CR_ADEN) == 0U); mock_channel = config->Channel; return HAL_OK; }
HAL_StatusTypeDef HAL_ADC_Start_DMA(ADC_HandleTypeDef *adc, uint32_t *buffer, uint32_t length)
{
    assert((TIM1->CR1 & TIM_CR1_CEN) == 0U);
    assert((TIM2->CR1 & TIM_CR1_CEN) == 0U);
    assert((TIM15->CR1 & TIM_CR1_CEN) == 0U);
    assert((adc->Instance->CR & ADC_CR_ADEN) != 0U);
    assert((adc->Instance->ISR & ADC_ISR_ADRDY) != 0U);
    assert(mock_channel == 8U && length == BOARD_ADC_RING_SIZE);
    mock_buffer = (volatile uint16_t *)(void *)buffer;
    mock_written = 0U;
    mock_dma.CNDTR = length;
    mock_dma.CCR = 1U;
    SET_BIT(adc->Instance->CR, ADC_CR_ADSTART);
    ++mock_dma_starts;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_DAC_SetValue(DAC_HandleTypeDef *dac, uint32_t channel, uint32_t alignment, uint32_t value)
{ (void)dac; (void)channel; (void)alignment; mock_dac_code = value; return HAL_OK; }
HAL_StatusTypeDef HAL_DAC_Start(DAC_HandleTypeDef *dac, uint32_t channel)
{ (void)dac; (void)channel; ++mock_dac_starts; SET_BIT(DAC1->CR, DAC_CR_EN1); return HAL_OK; }
void HAL_GPIO_Init(void *port, GPIO_InitTypeDef *config) { (void)port; (void)config; }

static void AdvanceUs(uint32_t us)
{
    DWT->CYCCNT += us * (BOARD_CORE_HZ / 1000000U);
}

static void FinishCalibration(void)
{
    AdcStream_Service();
    assert((ADC1->CR & ADC_CR_ADCAL) != 0U);
    CLEAR_BIT(ADC1->CR, ADC_CR_ADCAL);
    AdcStream_Service();
    AdvanceUs(2U);
    AdcStream_Service();
    AdcStream_Service();
    assert((ADC1->CR & ADC_CR_ADEN) != 0U);
    ADC1->ISR = ADC_ISR_ADRDY;
    AdcStream_Service();
    assert(AdcStream_IsRunning());
    assert((TIM2->CR1 & TIM_CR1_CEN) != 0U);
}

static void Produce(uint16_t value)
{
    uint32_t modulo;
    mock_buffer[mock_written % BOARD_ADC_RING_SIZE] = value;
    ++mock_written;
    modulo = mock_written % BOARD_ADC_RING_SIZE;
    mock_tim1.CNT = mock_written & 65535U;
    mock_tim15.CNT = mock_written >> 16;
    mock_dma.CNDTR = (modulo == 0U) ? BOARD_ADC_RING_SIZE : BOARD_ADC_RING_SIZE - modulo;
    AdvanceUs(10U);
    mock_ms = mock_written / 100U;
    AdcStream_Service();
}

static void TestStream(void)
{
    uint32_t i;
    adc_stream_snapshot_t snapshot;
    adc_stream_view_t view;
    TIM16->PSC = 79U;
    TIM16->CR1 = TIM_CR1_ARPE;
    assert(AnalogOut_Init() == BOARD_OK && mock_dac_starts == 1U);
    assert(mock_dac_code == 2048U);
    EmitterPwm_Init();
    assert(AdcStream_Start() == BOARD_OK);
    assert(mock_dma_starts == 0U);
    AdvanceUs(101U);
    AdcStream_Service();
    FinishCalibration();
    assert(mock_dma_starts == 1U);
    Produce(4095U); /* 启动首组不得被统计 */
    for (i = 1U; i <= 512U; ++i) Produce((i & 1U) ? 2000U : 2100U);
    assert(s_adc_samples == 512U);
    assert(s_adc_last_count == 256U && s_adc_last_min == 2000U && s_adc_last_max == 2100U);
    assert(s_adc_last_mean == 2050U && s_adc_last_rms == 50U);
    for (i = 0U; i < 128U; ++i) {
        uint32_t consumed = s_adc_samples;
        uint32_t dropped = s_adc_read_dropped;
        uint32_t retried = s_adc_read_retries;
        uint32_t busy = s_adc_snapshot_busy;
        mock_timer_access_count = 0U;
        /* 轮流击中前快照、视图获取、读取后快照和最终校验的普通采样边沿。 */
        mock_timer_access_target = ((i % 4U) + 1U) * 2U;
        mock_timer_edge_injected = false;
        Produce(2048U);
        assert(mock_timer_edge_injected);
        assert(AdcStream_IsRunning());
        assert(s_adc_overruns == 0U && s_adc_dma_errors == 0U && s_adc_clock_errors == 0U);
        assert(s_adc_read_dropped == dropped); /* 忙状态不得消费或丢弃待提交切片。 */
        assert(s_adc_samples == consumed);
        assert(s_adc_read_retries == retried + 1U && s_adc_snapshot_busy == busy + 1U);
        AdcStream_Service();
        assert(s_adc_samples == consumed + 1U);
        assert(s_adc_read_dropped == dropped);
    }
    assert(AdcStream_GetSnapshot(&snapshot) == BOARD_OK);
    assert(AdcStream_GetView(&snapshot, 1U, 16U, &view) == BOARD_OK);
    assert(view.trigger_tick == snapshot.run_start_ticks + 2U);
    for (i = 0U; i < 8192U; ++i) Produce(2048U);
    assert(AdcStream_IsRunning());
    assert(AdcStream_GetSnapshot(&snapshot) == BOARD_OK);
    assert(AdcStream_ValidateView(&view, &snapshot) == BOARD_EXPIRED);
    assert(!AdcStream_ViewStillValid(&view, &snapshot));
    assert(AdcStream_GetView(&snapshot, 8190U, 16U, &view) == BOARD_OK);
    assert(view.length[0] == 2U && view.length[1] == 14U);
    /* 真正制造消费者长期落后：每圈生产128点、消费上限64点，覆盖仍应报丢弃。 */
    for (i = 0U; i < 140U; ++i) {
        uint32_t j;
        for (j = 0U; j < 128U; ++j) {
            mock_buffer[mock_written % BOARD_ADC_RING_SIZE] = 2048U;
            ++mock_written;
        }
        mock_tim1.CNT = mock_written & 65535U;
        mock_tim15.CNT = mock_written >> 16;
        mock_dma.CNDTR = BOARD_ADC_RING_SIZE - (mock_written % BOARD_ADC_RING_SIZE);
        AdvanceUs(1280U);
        mock_ms = mock_written / 100U;
        AdcStream_Service();
    }
    assert(AdcStream_IsRunning());
    assert(s_adc_read_overwritten != 0U && s_adc_read_dropped == s_adc_read_overwritten);
    assert(s_adc_backlog_max > (BOARD_ADC_RING_SIZE - BOARD_ADC_READ_GUARD));
    /* 整圈丢失，即使 CNDTR 相同也必须由硬件节拍识别。 */
    TIM1->CNT += 8192U;
    AdcStream_Service();
    assert(AdcStream_State() == ADC_STREAM_FAULT);
    assert(mock_pulse_cancels != 0U && (TIM2->CR1 & TIM_CR1_CEN) == 0U);
    assert((DAC1->CR & DAC_CR_EN1) != 0U && mock_dac_starts == 1U);
}

static void TestRecoverAndDiagnosis(void)
{
    adc_diagnostic_t result;
    uint32_t i;
    assert(AdcStream_Recover() == BOARD_OK);
    CLEAR_BIT(ADC1->CR, ADC_CR_ADSTART | ADC_CR_ADSTP);
    AdcStream_Service();
    CLEAR_BIT(ADC1->CR, ADC_CR_ADEN | ADC_CR_ADDIS);
    AdcStream_Service();
    AdcStream_Service();
    FinishCalibration();
    assert(s_adc_segment == 2U);
    assert(AdcStream_DiagnosticRequest(7U) == BOARD_OK);
    CLEAR_BIT(ADC1->CR, ADC_CR_ADSTART | ADC_CR_ADSTP);
    AdcStream_Service();
    CLEAR_BIT(ADC1->CR, ADC_CR_ADEN | ADC_CR_ADDIS);
    AdcStream_Service();
    for (i = 0U; i < 3U; ++i) {
        uint32_t expected = (i == 0U) ? 5U : ((i == 1U) ? 6U : 8U);
        AdcStream_Service();
        assert(mock_channel == expected);
        ADC1->ISR = ADC_ISR_ADRDY;
        AdcStream_Service();
        CLEAR_BIT(ADC1->CR, ADC_CR_ADSTART);
        ADC1->ISR = ADC_ISR_EOC;
        ADC1->DR = 4095U;
        AdcStream_Service(); /* 首组诊断结果同样丢弃 */
        CLEAR_BIT(ADC1->CR, ADC_CR_ADSTART);
        ADC1->ISR = ADC_ISR_EOC;
        ADC1->DR = 1000U + i;
        AdcStream_Service();
        AdcStream_Service();
        CLEAR_BIT(ADC1->CR, ADC_CR_ADEN | ADC_CR_ADDIS);
        AdcStream_Service();
    }
    AdcStream_Service();
    AdcStream_Service();
    FinishCalibration();
    assert(AdcStream_DiagnosticPoll(&result) == BOARD_OK);
    assert(result.result == BOARD_OK && result.segment == 3U);
    assert(result.sample[0] == 1000U && result.sample[1] == 1001U && result.sample[2] == 1002U);
    assert(mock_channel == 8U && hadc1.Init.ExternalTrigConv == ADC_EXTERNALTRIG_T2_TRGO);
    assert(hadc1.Init.DMAContinuousRequests == ENABLE);
    assert((DAC1->CR & DAC_CR_EN1) != 0U && mock_dac_starts == 1U);
}

static void TestAnalogAndPwm(void)
{
    uint32_t before = DWT->CYCCNT;
    assert(AnalogOut_SetThreshold(4096U) == BOARD_INVALID);
    assert(AnalogOut_SetThreshold(1234U) == BOARD_OK && mock_dac_code == 1234U);
    assert(mock_dac_starts == 1U);
    assert(DWT->CYCCNT == before && !AnalogOut_ThresholdSettled());
    ++mock_ms;
    assert(AnalogOut_ThresholdSettled());
    assert(EmitterPwm_Enable() == BOARD_NOT_READY);
    assert(EmitterPwm_Configure(1000U, 200U) == BOARD_OK);
    assert((TIM16->CR1 & TIM_CR1_CEN) == 0U);
    assert(EmitterPwm_Enable() == BOARD_OK);
    TIM16->CNT = 123U;
    assert(EmitterPwm_Configure(800U, 100U) == BOARD_OK);
    assert(TIM16->ARR == 799U && TIM16->CCR1 == 100U && TIM16->CNT == 123U);
    assert((TIM16->CR1 & TIM_CR1_CEN) != 0U && (TIM16->CR1 & TIM_CR1_UDIS) == 0U);
    assert(EmitterPwm_Configure(65536U, 65536U) == BOARD_INVALID);
    EmitterPwm_Disable();
    assert((TIM16->CR1 & TIM_CR1_CEN) == 0U);
}

static void TestStopAndRestart(void)
{
    assert(AdcStream_Stop() == BOARD_OK);
    CLEAR_BIT(ADC1->CR, ADC_CR_ADSTART | ADC_CR_ADSTP);
    AdcStream_Service();
    CLEAR_BIT(ADC1->CR, ADC_CR_ADEN | ADC_CR_ADDIS);
    AdcStream_Service();
    assert(AdcStream_State() == ADC_STREAM_STOPPED);
    assert(AdcStream_Start() == BOARD_OK);
    AdvanceUs(101U);
    AdcStream_Service();
    FinishCalibration();
    assert(mock_opamp_starts == 1U && mock_dac_starts == 1U);
    assert(s_adc_segment == 4U);
}

static void TestClockRollover(void)
{
    uint64_t before, after;
    TIM1->CNT = 65534U;
    TIM15->CNT = 65535U;
    assert(SampleClock_Capture(&before, NULL, NULL) == BOARD_OK);
    TIM1->CNT = 0U;
    TIM15->CNT = 0U;
    assert(SampleClock_Capture(&after, NULL, NULL) == BOARD_BUSY);
    TIM1->CNT = 1U;
    assert(SampleClock_Capture(&after, NULL, NULL) == BOARD_OK);
    assert(after - before == 3U);
}

static void TestDiagnosticTimeout(void)
{
    adc_diagnostic_t result;
    assert(AdcStream_DiagnosticRequest(ADC_DIAGNOSTIC_CH5) == BOARD_OK);
    CLEAR_BIT(ADC1->CR, ADC_CR_ADSTART | ADC_CR_ADSTP);
    AdcStream_Service();
    CLEAR_BIT(ADC1->CR, ADC_CR_ADEN | ADC_CR_ADDIS);
    AdcStream_Service();
    AdcStream_Service();
    ADC1->ISR = 0U;
    mock_ms += 11U; /* ADC Ready 故障也必须走恢复 CH8 的共同出口。 */
    AdcStream_Service();
    assert(AdcStream_DiagnosticPoll(&result) == BOARD_BUSY);
    CLEAR_BIT(ADC1->CR, ADC_CR_ADSTART | ADC_CR_ADSTP);
    AdcStream_Service();
    CLEAR_BIT(ADC1->CR, ADC_CR_ADEN | ADC_CR_ADDIS);
    AdcStream_Service();
    AdcStream_Service();
    FinishCalibration();
    assert(AdcStream_DiagnosticPoll(&result) == BOARD_OK);
    assert(result.result == BOARD_ERROR && result.pending_mask == ADC_DIAGNOSTIC_CH5);
    assert(mock_channel == 8U && AdcStream_IsRunning());
    assert((DAC1->CR & DAC_CR_EN1) != 0U && mock_dac_starts == 1U);
}

static void TestBoundaryClockStall(void)
{
    assert(AdcStream_IsRunning());
    TIM1->CNT = 0U;
    mock_ms += 3U;
    AdcStream_Service();
    assert(AdcStream_State() == ADC_STREAM_FAULT);
    assert((TIM2->CR1 & TIM_CR1_CEN) == 0U);
    assert((DAC1->CR & DAC_CR_EN1) != 0U);
}

int main(void)
{
    TestStream(); TestRecoverAndDiagnosis(); TestAnalogAndPwm();
    TestStopAndRestart(); TestClockRollover(); TestDiagnosticTimeout(); TestBoundaryClockStall();
    puts("PASS: real ADC snapshot BUSY retries at all four stages, true overwrite detection, startup, ring, recovery, maintenance, DAC, PWM");
    return 0;
}
