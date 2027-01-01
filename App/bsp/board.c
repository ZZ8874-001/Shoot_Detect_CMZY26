#include "board.h"
void Board_ClearAdcPending(void)
{
    HAL_NVIC_ClearPendingIRQ(DMA2_Channel3_IRQn);
    HAL_NVIC_ClearPendingIRQ(ADC1_IRQn);
}
bool Board_AdcDmaArmed(const volatile uint16_t *buffer,uint32_t points)
{
    uint32_t mask=DMA_CCR_CIRC|DMA_CCR_MINC|DMA_CCR_PINC|DMA_CCR_MSIZE|DMA_CCR_PSIZE|
                  DMA_CCR_DIR|DMA_CCR_MEM2MEM;
    uint32_t expected=DMA_CCR_CIRC|DMA_CCR_MINC|DMA_CCR_MSIZE_0|DMA_CCR_PSIZE_0;
    return hdma_adc1.Instance==DMA2_Channel3 && hdma_adc1.Instance->CNDTR==points &&
        hdma_adc1.Instance->CMAR==(uint32_t)(uintptr_t)buffer &&
        hdma_adc1.Instance->CPAR==(uint32_t)(uintptr_t)&ADC1->DR &&
        (hdma_adc1.Instance->CCR&DMA_CCR_EN)!=0U && (hdma_adc1.Instance->CCR&mask)==expected &&
        (ADC1->CR&(ADC_CR_ADEN|ADC_CR_ADSTART))==(ADC_CR_ADEN|ADC_CR_ADSTART) &&
        (ADC1->CFGR&(ADC_CFGR_DMAEN|ADC_CFGR_DMACFG))==(ADC_CFGR_DMAEN|ADC_CFGR_DMACFG) &&
        (TIM2->CR1&TIM_CR1_CEN)==0U && (TIM1->CR1&TIM_CR1_CEN)==0U && (TIM15->CR1&TIM_CR1_CEN)==0U &&
        TIM2->CNT==0U && TIM1->CNT==0U && TIM15->CNT==0U &&
        NVIC_GetEnableIRQ(DMA2_Channel3_IRQn)!=0U && NVIC_GetEnableIRQ(ADC1_IRQn)!=0U;
}

static bool Board_PulseDmaValid(const DMA_HandleTypeDef *dma,
                                const DMA_Channel_TypeDef *instance)
{
    return (dma != NULL) && (dma->Instance == instance) &&
        (dma->Init.Request == DMA_REQUEST_7) &&
        (dma->Init.Direction == DMA_MEMORY_TO_PERIPH) &&
        (dma->Init.Mode == DMA_NORMAL) &&
        (dma->Init.MemInc == DMA_MINC_DISABLE) &&
        (dma->Init.PeriphInc == DMA_PINC_DISABLE) &&
        (dma->Init.MemDataAlignment == DMA_MDATAALIGN_HALFWORD) &&
        (dma->Init.PeriphDataAlignment == DMA_PDATAALIGN_HALFWORD);
}

uint32_t Board_CheckConfiguration(void)
{
    uint32_t faults = 0U;
    if ((HAL_RCC_GetHCLKFreq() != BOARD_CORE_HZ) ||
        (HAL_RCC_GetPCLK1Freq() != BOARD_CORE_HZ) ||
        (HAL_RCC_GetPCLK2Freq() != BOARD_CORE_HZ)) {
        faults |= BOARD_CONFIG_CLOCK;
    }
    if ((hadc1.Init.ClockPrescaler != ADC_CLOCK_SYNC_PCLK_DIV2) ||
        (hadc1.Init.ExternalTrigConv != ADC_EXTERNALTRIG_T2_TRGO) ||
        (hadc1.Init.ExternalTrigConvEdge != ADC_EXTERNALTRIGCONVEDGE_RISING) ||
        (hadc1.Init.Resolution != ADC_RESOLUTION_12B) ||
        (hadc1.Init.DataAlign != ADC_DATAALIGN_RIGHT) ||
        (hadc1.Init.NbrOfConversion != 1U) ||
        (hadc1.Init.ScanConvMode != ADC_SCAN_DISABLE) ||
        (hadc1.Init.ContinuousConvMode != DISABLE) ||
        (hadc1.Init.DMAContinuousRequests != ENABLE) ||
        (hadc1.Init.OversamplingMode != ENABLE) ||
        (hadc1.Init.Oversampling.Ratio != ADC_OVERSAMPLING_RATIO_4) ||
        (hadc1.Init.Oversampling.RightBitShift != ADC_RIGHTBITSHIFT_2) ||
        (hadc1.Init.Oversampling.TriggeredMode != ADC_TRIGGEREDMODE_SINGLE_TRIGGER) ||
        (hadc1.Init.Oversampling.OversamplingStopReset != ADC_REGOVERSAMPLING_RESUMED_MODE) ||
        ((ADC1->SQR1 & ADC_SQR1_SQ1) != (BOARD_ADC_STREAM_NUMBER << ADC_SQR1_SQ1_Pos)) ||
        ((ADC1->DIFSEL & (ADC_DIFSEL_DIFSEL_5 | ADC_DIFSEL_DIFSEL_6)) != ADC_DIFSEL_DIFSEL_5) ||
        ((ADC1->SMPR1 & (ADC_SMPR1_SMP5 | ADC_SMPR1_SMP6)) !=
         ((ADC_SAMPLETIME_12CYCLES_5 << ADC_SMPR1_SMP5_Pos) |
          (ADC_SAMPLETIME_12CYCLES_5 << ADC_SMPR1_SMP6_Pos)))) {
        faults |= BOARD_CONFIG_ADC;
    }
    if ((hadc1.DMA_Handle != &hdma_adc1) ||
        (hdma_adc1.Instance != DMA2_Channel3) ||
        (hdma_adc1.Init.Request != DMA_REQUEST_0) ||
        (hdma_adc1.Init.Direction != DMA_PERIPH_TO_MEMORY) ||
        (hdma_adc1.Init.Mode != DMA_CIRCULAR) ||
        (hdma_adc1.Init.MemInc != DMA_MINC_ENABLE) ||
        (hdma_adc1.Init.PeriphInc != DMA_PINC_DISABLE) ||
        (hdma_adc1.Init.MemDataAlignment != DMA_MDATAALIGN_HALFWORD) ||
        (hdma_adc1.Init.PeriphDataAlignment != DMA_PDATAALIGN_HALFWORD)) {
        faults |= BOARD_CONFIG_ADC_DMA;
    }
    if ((TIM2->PSC != 0U) || (TIM2->ARR != BOARD_TIM2_ARR) || (TIM2->CCR2 != BOARD_TIM2_CCR2) ||
        ((TIM2->SMCR & (TIM_SMCR_ECE | TIM_SMCR_ETPS | TIM_SMCR_ETF | TIM_SMCR_ETP)) !=
         (TIM_SMCR_ECE | TIM_CLOCKPRESCALER_DIV2)) ||
        ((TIM2->CR2 & TIM_CR2_MMS) != TIM_TRGO_UPDATE)) {
        faults |= BOARD_CONFIG_TIM2;
    }
    if ((TIM1->PSC != 0U) || (TIM1->ARR != UINT16_MAX) ||
        (TIM15->PSC != 0U) || (TIM15->ARR != UINT16_MAX) ||
        (TIM1->RCR != 0U) || (TIM15->RCR != 0U) ||
        ((TIM1->SMCR & (TIM_SMCR_SMS | TIM_SMCR_TS)) !=
         (TIM_SLAVEMODE_EXTERNAL1 | TIM_TS_ITR1)) ||
        ((TIM15->SMCR & (TIM_SMCR_SMS | TIM_SMCR_TS)) !=
         (TIM_SLAVEMODE_EXTERNAL1 | TIM_TS_ITR0)) ||
        ((TIM1->CR2 & TIM_CR2_MMS) != TIM_TRGO_UPDATE)) {
        faults |= BOARD_CONFIG_CASCADE;
    }
    if (!Board_PulseDmaValid(htim1.hdma[TIM_DMA_ID_CC1], DMA1_Channel2) ||
        !Board_PulseDmaValid(htim1.hdma[TIM_DMA_ID_CC2], DMA1_Channel3)) {
        faults |= BOARD_CONFIG_PULSE_DMA;
    }
    if ((hcan1.Init.Prescaler != BOARD_CAN_PRESCALER) ||
        (hcan1.Init.TimeSeg1 != CAN_BS1_12TQ) ||
        (hcan1.Init.TimeSeg2 != CAN_BS2_3TQ) ||
        (hcan1.Init.SyncJumpWidth != CAN_SJW_1TQ) ||
        (hcan1.Init.AutoBusOff != ENABLE) ||
        (hcan1.Init.AutoRetransmission != ENABLE)) {
        faults |= BOARD_CONFIG_CAN;
    }
    if (*(const volatile uint16_t *)FLASHSIZE_BASE < BOARD_FLASH_MIN_KB) {
        faults |= BOARD_CONFIG_FLASH;
    }
    if ((htim16.Init.Prescaler != BOARD_TIM16_PRESCALER) ||
        ((TIM16->CR1 & TIM_CR1_ARPE) == 0U) ||
        ((TIM16->CCMR1 & TIM_CCMR1_OC1PE) == 0U)) {
        faults |= BOARD_CONFIG_PWM;
    }
    return faults;
}

void Board_InitRuntime(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0U;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    /* 生成的 DAC/TIM16 DMA 预留可以存在，但本版不启动它们。 */
    HAL_NVIC_DisableIRQ(TIM6_DAC_IRQn);
    HAL_NVIC_SetPriority(TIM1_CC_IRQn, 0U, 0U);
    HAL_NVIC_SetPriority(DMA2_Channel3_IRQn, 1U, 0U);
    HAL_NVIC_SetPriority(DMA1_Channel2_IRQn, 2U, 0U);
    HAL_NVIC_SetPriority(DMA1_Channel3_IRQn, 2U, 0U);
    HAL_NVIC_SetPriority(ADC1_IRQn, 2U, 0U);
    HAL_NVIC_ClearPendingIRQ(TIM1_CC_IRQn);
    HAL_NVIC_ClearPendingIRQ(DMA1_Channel2_IRQn);
    HAL_NVIC_ClearPendingIRQ(DMA1_Channel3_IRQn);
    HAL_NVIC_ClearPendingIRQ(DMA2_Channel3_IRQn);
    HAL_NVIC_ClearPendingIRQ(ADC1_IRQn);
    HAL_NVIC_EnableIRQ(TIM1_CC_IRQn);
    HAL_NVIC_EnableIRQ(DMA1_Channel2_IRQn);
    HAL_NVIC_EnableIRQ(DMA1_Channel3_IRQn);
    HAL_NVIC_EnableIRQ(ADC1_IRQn);
    HAL_NVIC_EnableIRQ(DMA2_Channel3_IRQn);
}

void Board_McuUid(uint32_t uid[3])
{
    /* 96位器件唯一标识，只读寄存器；供录制协议身份核对。 */
    uid[0] = *(const volatile uint32_t *)(UID_BASE + 0U);
    uid[1] = *(const volatile uint32_t *)(UID_BASE + 4U);
    uid[2] = *(const volatile uint32_t *)(UID_BASE + 8U);
}

void Board_EmergencyOutputsLow(void)
{
    /* 强制输出无效不停止 TIM1，避免破坏共用时间基准。 */
    TIM1->DIER &= ~(TIM_DIER_CC1DE | TIM_DIER_CC2DE | TIM_DIER_CC1IE | TIM_DIER_CC2IE);
    MODIFY_REG(TIM1->CCMR1, TIM_CCMR1_OC1M | TIM_CCMR1_OC2M,
               TIM_OCMODE_FORCED_INACTIVE |
               (TIM_OCMODE_FORCED_INACTIVE << (TIM_CCMR1_OC2M_Pos - TIM_CCMR1_OC1M_Pos)));
    MODIFY_REG(TIM16->CCMR1, TIM_CCMR1_OC1M, TIM_OCMODE_FORCED_INACTIVE);
    TIM16->CCR1 = 0U;
    Board_EmitterPinLow();
    Board_PulsePinsLow();
}
