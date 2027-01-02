#include "mock_runtime.h"
#include "adc_stream.h"
#include "power_monitor.h"
#include "pulse_out.h"
#include "main_app.h"
#include "emitter_pwm.h"
#include "mock_flash.h"
#include "shot_timing.h"
#include <assert.h>
#include <string.h>
#include <math.h>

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
ADC_HandleTypeDef hadc1={.Instance=ADC1};
DMA_HandleTypeDef hdma_adc1={.Instance=&mock_dma};
CAN_HandleTypeDef hcan1={.Instance=CAN1,.State=HAL_CAN_STATE_READY};
COMP_HandleTypeDef hcomp2;
DAC_HandleTypeDef hdac1;
OPAMP_HandleTypeDef hopamp1;
TIM_HandleTypeDef htim1, htim2, htim15, htim16;
static DMA_Channel_TypeDef mock_dma_tim1_ch1, mock_dma_tim1_ch2;
DMA_HandleTypeDef hdma_tim1_ch1 = {.Instance = &mock_dma_tim1_ch1};
DMA_HandleTypeDef hdma_tim1_ch2 = {.Instance = &mock_dma_tim1_ch2};
volatile board_boot_metrics_t s_board;
mock_runtime_t mock;

TIM_TypeDef *Mock_Timer1Access(void)
{
    if ((mock.timer_access_target!=0U)&&(++mock.timer_access_count==mock.timer_access_target)) {
        ++mock_tim1.CNT; mock.timer_access_target=0U; mock.timer_edge_injected=true;
    }
    return &mock_tim1;
}
void Mock_Init(void)
{
    MockFlash_Init();
    mock=(mock_runtime_t){.factory_vref=1500U,.vref_code=1364U,.reference_code=2048U,
        .tia_code=2048U,.stream_code=2048U,.follower_code=2048U,
        .illuminated_tia_code=1984U,.illuminated_stream_code=2080U,.clock_hz=100000U,.clock_present=true,
        .software_conversions=true,.calibration_completes=true,.ready_completes=true,
        .stop_completes=true,.disable_completes=true,.differential_calibration_completes=true};
    ADC1->CR=ADC_CR_DEEPPWD;
    TIM16->PSC=79U; TIM16->CR1=TIM_CR1_ARPE;
    hadc1.Init.ExternalTrigConv=ADC_EXTERNALTRIG_T2_TRGO;
    hadc1.Init.ExternalTrigConvEdge=ADC_EXTERNALTRIGCONVEDGE_RISING;
    hadc1.Init.DMAContinuousRequests=ENABLE;
    hopamp1.Init.Mode=OPAMP_FOLLOWER_MODE;
    hopamp1.Init.PowerSupplyRange=OPAMP1_CSR_OPARANGE;
    OPAMP1->CSR=OPAMP1_CSR_OPARANGE|OPAMP_FOLLOWER_MODE;
    CAN1->MSR=CAN_MSR_INAK|CAN_MSR_SLAK;
    htim1.Instance = &mock_tim1;
    mock_dma_tim1_ch1.CCR = 0U;
    mock_dma_tim1_ch1.CNDTR = 0U;
    mock_dma_tim1_ch2.CCR = 0U;
    mock_dma_tim1_ch2.CNDTR = 0U;
}
uint32_t HAL_GetTick(void) { return (uint32_t)(mock.microseconds/1000U); }
uint32_t Board_CheckConfiguration(void) { return mock.config_faults; }
void Board_InitRuntime(void) { }
void Board_ClearAdcPending(void) { }
bool Board_AdcDmaArmed(const volatile uint16_t *buffer,uint32_t points)
{
    return !mock.dma_arming_fails&&buffer==mock.buffer&&mock_dma.CNDTR==points&&
        (mock_dma.CCR&DMA_CCR_EN)!=0U&&(ADC1->CR&ADC_CR_ADSTART)!=0U;
}
void Board_BootMark(board_boot_stage_t stage) { s_board.stage=(uint32_t)stage; }
void Board_BootComplete(board_boot_stage_t stage) { s_board.completed_mask|=1UL<<(uint32_t)stage; }
void Board_EarlyInit(void) { }
bool Board_HandleInitFailure(void) { return false; }
void Board_EmergencyOutputsLow(void) { }
void Board_EmitterPinLow(void)
{
    mock.emitter_pin_low=true; ++mock.emitter_low_calls;
}
void Board_EmitterPinAlternate(void)
{
    mock.emitter_pin_low=false;
}
void Board_PulsePinsLow(void) { mock.pulse_pin_low=true; }
void Board_PulsePinsAlternate(void) { mock.pulse_pin_low=false; }
uint32_t Board_VrefintCalibration(void) { return mock.factory_vref; }
void Board_ResetAdc(void) { memset(&mock_adc,0,sizeof(mock_adc)); ++mock.reset_count; }
#ifndef MOCK_REAL_PULSE_OUT
void PulseOut_Init(void) { mock.pulse_pin_low=true; }
void PulseOut_Service(void) { }
bool PulseOut_IsIdle(void) { return true; }
void PulseOut_CancelAll(void) { ++mock.pulse_cancels; }
board_result_t PulseOut_Schedule(pulse_channel_t channel,uint64_t ticks)
{ (void)channel; (void)ticks; return BOARD_OK; }
board_result_t PulseOut_SchedulePair(uint64_t exit_tick,uint64_t center_tick,uint32_t *mask)
{
    ++mock.pulse_pair_calls;
    mock.pulse_pair_exit=exit_tick;
    mock.pulse_pair_center=center_tick;
    if(mock.pulse_pair_busy!=0U) {
        --mock.pulse_pair_busy;
        mock.pulse_pair_mask=0U;
        if(mask!=NULL)*mask=0U;
        return BOARD_BUSY;
    }
    uint32_t m=mock.pulse_pair_result==BOARD_OK ?
        (1UL<<BOARD_PULSE_CHANNELS)-1UL : mock.pulse_pair_forced_mask;
    if(mask!=NULL)*mask=m;
    mock.pulse_pair_mask=m;
    if(m!=0U)++mock.pulse_pair_successes;
    return mock.pulse_pair_result;
}
#endif
HAL_StatusTypeDef HAL_DMA_Start_IT(DMA_HandleTypeDef *dma, uintptr_t source,
                                   uintptr_t destination, uint32_t length)
{
    if ((dma == NULL) || (dma->Instance == NULL)) return HAL_ERROR;
    dma->Instance->source = source;
    dma->Instance->destination = destination;
    dma->Instance->CNDTR = length;
    dma->Instance->CCR |= DMA_CCR_EN;
    return HAL_OK;
}
void BoardLed_Init(void) { }
void BoardLed_Service(void) { }
void BoardLed_SetStatus(bool on) { (void)on; }
void BoardLed_ConfirmEvent(void) { }
HAL_StatusTypeDef HAL_OPAMP_Start(OPAMP_HandleTypeDef *opamp)
{ (void)opamp; ++mock.opamp_starts; if(mock.opamp_fails)return HAL_ERROR;
  SET_BIT(OPAMP1->CSR,OPAMP_CSR_OPAMPxEN); return HAL_OK; }
HAL_StatusTypeDef HAL_ADC_Init(ADC_HandleTypeDef *adc)
{
    assert((adc->Instance->CR&(ADC_CR_ADEN|ADC_CR_ADSTART|ADC_CR_DEEPPWD))==0U);
    assert((adc->Instance->CR&ADC_CR_ADVREGEN)!=0U);
    if (mock.adc_inits++==0U) mock.init_first_us=(uint32_t)mock.microseconds;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_ADC_ConfigChannel(ADC_HandleTypeDef *adc,ADC_ChannelConfTypeDef *config)
{
    assert((adc->Instance->CR&ADC_CR_ADEN)==0U);
    if(config->Channel==ADC_CHANNEL_6) assert((ADC1->DIFSEL&(1UL<<5))==0U);
    mock.channel=config->Channel; mock.sampling_time=config->SamplingTime; mock.single_diff=config->SingleDiff;
    MODIFY_REG(ADC1->DIFSEL,1UL<<config->Channel,
        config->SingleDiff==ADC_DIFFERENTIAL_ENDED?1UL<<config->Channel:0U);
    return HAL_OK;
}
HAL_StatusTypeDef HAL_ADC_Start_DMA(ADC_HandleTypeDef *adc,uint32_t *buffer,uint32_t length)
{
    assert((TIM1->CR1&TIM_CR1_CEN)==0U&&(TIM2->CR1&TIM_CR1_CEN)==0U&&(TIM15->CR1&TIM_CR1_CEN)==0U);
    assert((adc->Instance->CR&ADC_CR_ADEN)!=0U&&(adc->Instance->ISR&ADC_ISR_ADRDY)!=0U);
    assert(mock.channel==ADC_CHANNEL_5&&mock.single_diff==ADC_DIFFERENTIAL_ENDED&&
        mock.sampling_time==ADC_SAMPLETIME_12CYCLES_5&&length==BOARD_ADC_RING_SIZE);
    assert((ADC1->DIFSEL&((1UL<<5)|(1UL<<6)))==(1UL<<5));
    assert((ADC1->CALFACT&ADC_CALFACT_CALFACT_S)==17U&&
        ((ADC1->CALFACT&ADC_CALFACT_CALFACT_D)>>ADC_CALFACT_CALFACT_D_Pos)==29U);
    mock.buffer=(volatile uint16_t *)(void *)buffer; mock.written=0U;
    for(uint32_t i=0U;i<length;++i)assert(mock.buffer[i]==0U);
    mock_dma.CNDTR=length; mock_dma.CCR=DMA_CCR_EN;
    SET_BIT(adc->Instance->CR,ADC_CR_ADSTART); ++mock.dma_starts;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_DAC_SetValue(DAC_HandleTypeDef *dac,uint32_t channel,uint32_t alignment,uint32_t value)
{ (void)dac;(void)channel;(void)alignment; mock.dac_code=value;
  return (mock.dac_fails || mock.microseconds < mock.dac_ready_us)?HAL_ERROR:HAL_OK; }
HAL_StatusTypeDef HAL_DAC_Start(DAC_HandleTypeDef *dac,uint32_t channel)
{ (void)dac;(void)channel; ++mock.dac_starts; SET_BIT(DAC1->CR,DAC_CR_EN1); return HAL_OK; }
void HAL_GPIO_Init(void *port,GPIO_InitTypeDef *config) { (void)port; (void)config; }

HAL_StatusTypeDef HAL_CAN_ConfigFilter(CAN_HandleTypeDef *can,CAN_FilterTypeDef *filter)
{ (void)can;(void)filter; return mock.filter_fails?HAL_ERROR:HAL_OK; }
HAL_StatusTypeDef HAL_CAN_ActivateNotification(CAN_HandleTypeDef *can,uint32_t mask)
{ (void)can; if (mock.notify_fails) return HAL_ERROR; CAN1->IER=mask; return HAL_OK; }
uint32_t HAL_CAN_GetError(CAN_HandleTypeDef *can) { return can->ErrorCode; }
uint32_t HAL_CAN_IsTxMessagePending(CAN_HandleTypeDef *can,uint32_t mailbox) { (void)can;(void)mailbox;return 0U; }
uint32_t HAL_CAN_GetTxMailboxesFreeLevel(CAN_HandleTypeDef *can) { (void)can;return 3U; }
HAL_StatusTypeDef HAL_CAN_AddTxMessage(CAN_HandleTypeDef *can,CAN_TxHeaderTypeDef *h,const uint8_t d[],uint32_t *m)
{
    (void)can;
    if(h->StdId==SHOT_FRAME_BASE&&h->DLC==SHOT_WIRE_DLC) {
        ++mock.shot_header_count;
        mock.shot_header_flags=d[SHOT_WIRE_FLAGS_OFFSET];
        mock.shot_header_epoch=((uint32_t)d[SHOT_WIRE_EPOCH_OFFSET]<<24U)|
            ((uint32_t)d[SHOT_WIRE_EPOCH_OFFSET+1U]<<16U)|
            ((uint32_t)d[SHOT_WIRE_EPOCH_OFFSET+2U]<<8U)|
            (uint32_t)d[SHOT_WIRE_EPOCH_OFFSET+3U];
    }
    /* 解码实际提交的五帧，供联合测试核对线上目标和实际模拟引脚边沿。 */
    if(ShotWire_Decode(&mock.shot_decoder,(uint16_t)h->StdId,(uint8_t)h->DLC,d,
                       mock.microseconds*1000U,&mock.shot_event))
        ++mock.shot_events;
    mock.can_tx_frames++;
    mock.can_tx_id=h->StdId;
    for(uint32_t i=0U;i<8U;++i)mock.can_tx_data[i]=i<h->DLC?d[i]:0U;
    *m=1U;return HAL_OK;
}
typedef struct { uint16_t id; uint8_t dlc; uint8_t data[8]; } mock_can_rx_frame_t;
static mock_can_rx_frame_t mock_can_rx[16];
static uint32_t mock_can_rx_read, mock_can_rx_write;
uint32_t HAL_CAN_GetRxFifoFillLevel(CAN_HandleTypeDef *can,uint32_t fifo)
{ (void)can;(void)fifo;return mock_can_rx_write-mock_can_rx_read; }
HAL_StatusTypeDef HAL_CAN_GetRxMessage(CAN_HandleTypeDef *can,uint32_t f,CAN_RxHeaderTypeDef *h,uint8_t d[])
{
    (void)can;(void)f;
    if(h==NULL||d==NULL||mock_can_rx_write==mock_can_rx_read)return HAL_ERROR;
    const mock_can_rx_frame_t *frame=&mock_can_rx[mock_can_rx_read%16U];
    h->StdId=frame->id;h->IDE=CAN_ID_STD;h->RTR=CAN_RTR_DATA;h->DLC=frame->dlc;
    for(uint32_t i=0U;i<8U;++i)d[i]=frame->data[i];
    ++mock_can_rx_read;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_CAN_AbortTxRequest(CAN_HandleTypeDef *can,uint32_t mailbox)
{ (void)can;(void)mailbox;return HAL_OK; }
void Mock_CanRxInject(uint16_t id,const uint8_t data[8])
{
    if(mock_can_rx_write-mock_can_rx_read>=16U)return;
    mock_can_rx_frame_t *frame=&mock_can_rx[mock_can_rx_write++%16U];
    frame->id=id;frame->dlc=8U;
    for(uint32_t i=0U;i<8U;++i)frame->data[i]=data[i];
    HAL_CAN_RxFifo0MsgPendingCallback(&hcan1);
}
void Mock_CanResetTx(void)
{
    mock.can_tx_frames=0U;mock.can_tx_id=0U;
    for(uint32_t i=0U;i<8U;++i)mock.can_tx_data[i]=0U;
}

void Mock_SetTime(uint64_t microseconds)
{ mock.microseconds=microseconds; DWT->CYCCNT=(uint32_t)(microseconds*(BOARD_CORE_HZ/1000000U)); }
#ifdef MOCK_REAL_PULSE_OUT
static void Mock_PulseEdge(uint32_t ch,bool level,uint64_t us)
{
    if(mock.pulse_level[ch]==level)return;
    mock.pulse_level[ch]=level;
    if(level){++mock.pulse_rises[ch];mock.pulse_rise_us[ch]=us;}
    else {++mock.pulse_falls[ch];mock.pulse_fall_us[ch]=us;}
}
#endif
void Mock_HardwareStep(uint32_t us)
{
    uint64_t previous=mock.microseconds;
    uint32_t i;
    mock.microseconds+=us; DWT->CYCCNT+=us*(BOARD_CORE_HZ/1000000U);
    if (mock.can_release) CAN1->MSR=0U;
    if ((ADC1->CR&ADC_CR_ADSTP)&&mock.stop_completes) CLEAR_BIT(ADC1->CR,ADC_CR_ADSTP|ADC_CR_ADSTART);
    if ((ADC1->CR&ADC_CR_ADDIS)&&mock.disable_completes) CLEAR_BIT(ADC1->CR,ADC_CR_ADDIS|ADC_CR_ADEN);
    if ((ADC1->CR&ADC_CR_ADCAL)&&mock.calibration_completes&&
        (((ADC1->CR&ADC_CR_ADCALDIF)==0U)||mock.differential_calibration_completes)) {
        if((ADC1->CR&ADC_CR_ADCALDIF)!=0U)
            MODIFY_REG(ADC1->CALFACT,ADC_CALFACT_CALFACT_D,29UL<<ADC_CALFACT_CALFACT_D_Pos);
        else MODIFY_REG(ADC1->CALFACT,ADC_CALFACT_CALFACT_S,17U);
        CLEAR_BIT(ADC1->CR,ADC_CR_ADCAL);
    }
    if ((ADC1->CR&ADC_CR_ADEN)&&mock.ready_completes) SET_BIT(ADC1->ISR,ADC_ISR_ADRDY);
    else CLEAR_BIT(ADC1->ISR,ADC_ISR_ADRDY);
    if ((ADC1->CR&ADC_CR_ADSTART)&&(hadc1.Init.ExternalTrigConv==ADC_SOFTWARE_START)&&mock.software_conversions) {
        if(EmitterPwm_IsEnabled())++mock.illuminated_diagnostic_groups;
        uint32_t tia=EmitterPwm_IsEnabled()?mock.illuminated_tia_code:mock.tia_code;
        uint32_t value=mock.channel==ADC_CHANNEL_VREFINT?mock.vref_code:
            mock.channel==ADC_CHANNEL_5?(mock.single_diff==ADC_DIFFERENTIAL_ENDED?
                (uint32_t)(2048+((int32_t)mock.reference_code-(int32_t)tia)/2):mock.reference_code):
            mock.channel==ADC_CHANNEL_6?tia:mock.follower_code;
        ADC1->DR=value; SET_BIT(ADC1->ISR,ADC_ISR_EOC); CLEAR_BIT(ADC1->CR,ADC_CR_ADSTART);
    }
    if (mock.clock_present&&(mock_tim2.CR1&TIM_CR1_CEN)) {
        uint32_t ticks=(uint32_t)((mock.microseconds*mock.clock_hz/1000000U)-(previous*mock.clock_hz/1000000U));
        for (i=0U;i<ticks;++i) {
            if (mock_tim1.CR1&TIM_CR1_CEN) {
                mock_tim1.CNT=(mock_tim1.CNT+1U)&65535U;
                if ((mock_tim1.CNT==0U)&&(mock_tim15.CR1&TIM_CR1_CEN)) mock_tim15.CNT=(mock_tim15.CNT+1U)&65535U;
#ifdef MOCK_REAL_PULSE_OUT
                uint64_t tick_us=((previous*mock.clock_hz/1000000U)+i+1U)*1000000U/mock.clock_hz;
                for (uint32_t ch=0U;ch<2U;++ch) {
                    uint32_t ie=ch==0U?TIM_DIER_CC1IE:TIM_DIER_CC2IE;
                    uint32_t de=ch==0U?TIM_DIER_CC1DE:TIM_DIER_CC2DE;
                    uint16_t ccr=(uint16_t)(ch==0U?mock_tim1.CCR1:mock_tim1.CCR2);
                    uint32_t shift=ch*(TIM_CCMR1_OC2M_Pos-TIM_CCMR1_OC1M_Pos);
                    uint32_t mode=(mock_tim1.CCMR1>>shift)&TIM_CCMR1_OC1M;
                    bool output=(mock_tim1.CCER&(ch==0U?TIM_CCER_CC1E:TIM_CCER_CC2E))!=0U&&
                                (mock_tim1.BDTR&TIM_BDTR_MOE)!=0U;
                    if(mode==TIM_OCMODE_FORCED_INACTIVE||!output)Mock_PulseEdge(ch,false,tick_us);
                    if(mock_tim1.CNT==ccr) {
                        /* 硬件翻转不依赖中断是否打开；先记录引脚，再模拟DMA与ISR。 */
                        if(output&&mode==TIM_OCMODE_TOGGLE)
                            Mock_PulseEdge(ch,!mock.pulse_level[ch],tick_us);
                        if ((mock_tim1.DIER&de)!=0U) {
                            DMA_HandleTypeDef *d=ch==0U?&hdma_tim1_ch1:&hdma_tim1_ch2;
                            if (((d->Instance->CCR&DMA_CCR_EN)!=0U)&&(d->Instance->CNDTR!=0U)&&
                                (d->Instance->source!=0U)&&(d->Instance->destination!=0U)) {
                                *(volatile uint32_t *)(uintptr_t)d->Instance->destination=
                                    (uint32_t)*(const uint16_t *)(uintptr_t)d->Instance->source;
                                d->Instance->CNDTR=0U; CLEAR_BIT(d->Instance->CCR,DMA_CCR_EN);
                            }
                        }
                        if ((mock_tim1.DIER&ie)!=0U) {
                            htim1.Instance=&mock_tim1;
                            htim1.Channel=ch==0U?HAL_TIM_ACTIVE_CHANNEL_1:HAL_TIM_ACTIVE_CHANNEL_2;
                            HAL_TIM_OC_DelayElapsedCallback(&htim1);
                        }
                    }
                }
#endif
            }
            if ((mock_dma.CCR&DMA_CCR_EN)&&(ADC1->CR&ADC_CR_ADSTART)&&mock.buffer) {
                uint32_t code=EmitterPwm_IsEnabled()?mock.illuminated_stream_code:mock.stream_code;
                if(!mock.hp_waveform && s_app.startup_stage==APP_START_HP_OFF) {
                    mock.hp_waveform=true;mock.hp_level=1.0f;mock.hp_response=0.0f;
                }
                if(mock.hp_waveform) {
                    bool on=s_app.startup_stage==APP_START_HP_ON || s_app.startup_stage==APP_START_HP_LIGHT_SETTLE ||
                            s_app.startup_stage==APP_START_READY;
                    float level=EmitterPwm_IsEnabled()?1.0f:0.0f;
                    mock.hp_response=(mock.hp_response+(on?300.0f:240.0f)*(level-mock.hp_level))*
                        expf(-1.0f/((float)mock.clock_hz*(on?0.12f:0.08f)));
                    mock.hp_level=level;
                    if(!mock.hp_no_response)code=(uint32_t)lroundf((float)code+mock.hp_response);
                    if(mock.hp_clipping)code=4095U;
                }
                if(mock.waveform_active&&mock.waveform!=NULL&&mock.waveform_len!=0U) {
                    uint32_t wi=mock.waveform_pos<mock.waveform_len?mock.waveform_pos:mock.waveform_len-1U;
                    code=mock.waveform[wi];
                    if(mock.waveform_pos<mock.waveform_len)++mock.waveform_pos;
                }
                mock.buffer[mock.written%BOARD_ADC_RING_SIZE]=(uint16_t)(code+(mock.alternating?(mock.written&1U):0U));
                ++mock.written;
                mock_dma.CNDTR=BOARD_ADC_RING_SIZE-(mock.written%BOARD_ADC_RING_SIZE);
            }
        }
    }
}
void Mock_DriverStep(uint32_t us) { Mock_HardwareStep(us); PowerMonitor_Service(); AdcStream_Service(); }
void Mock_AppStep(uint32_t us) { Mock_HardwareStep(us); App_OnTick1ms(); App_Loop(); }
void Mock_DriverFor(uint32_t us) { uint32_t i; for(i=0U;i<us;i+=5U) Mock_DriverStep(5U); }
void Mock_AppFor(uint32_t us) { uint32_t i; for(i=0U;i<us;i+=5U) Mock_AppStep(5U); }
