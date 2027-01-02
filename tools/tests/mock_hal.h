#ifndef DRIVER_TEST_MOCK_HAL_H
#define DRIVER_TEST_MOCK_HAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 跳过生成的 main.h，仅替代硬件边界，测试直接编译真实驱动实现。 */
#define __MAIN_H
#define STM32L4xx_LL_ADC_H
typedef enum { HAL_OK = 0, HAL_ERROR, HAL_BUSY, HAL_TIMEOUT } HAL_StatusTypeDef;
#define ENABLE 1U
#define DISABLE 0U
#define SET_BIT(r,b) ((r) |= (b))
#define CLEAR_BIT(r,b) ((r) &= ~(b))
#define MODIFY_REG(r,m,v) ((r) = ((r) & ~(m)) | (v))
#define __DMB() ((void)0)
static inline uint32_t __get_PRIMASK(void) { return 0U; }
static inline void __disable_irq(void) { }
static inline void __set_PRIMASK(uint32_t value) { (void)value; }

typedef struct { volatile uint32_t CR1, CR2, SMCR, DIER, SR, EGR, CCMR1, CCER, CNT, PSC, ARR, RCR, CCR1, CCR2, BDTR; } TIM_TypeDef;
typedef struct { volatile uint32_t ISR, IER, CR, CFGR, DR, CALFACT, DIFSEL; } ADC_TypeDef;
typedef struct { volatile uint32_t CCR, CNDTR, events; uintptr_t source, destination; } DMA_Channel_TypeDef;
typedef struct { volatile uint32_t CR; } DAC_TypeDef;
typedef struct { volatile uint32_t CSR; } COMP_TypeDef;
typedef struct { volatile uint32_t CYCCNT; } DWT_Type;
extern TIM_TypeDef mock_tim1, mock_tim2, mock_tim15, mock_tim16;
extern ADC_TypeDef mock_adc;
extern DMA_Channel_TypeDef mock_dma;
extern DAC_TypeDef mock_dac;
extern COMP_TypeDef mock_comp;
extern COMP_TypeDef mock_opamp;
extern DWT_Type mock_dwt;
#if defined(DRIVER_TEST_CLOCK_READ_HOOK)
TIM_TypeDef *Mock_Timer1Access(void);
#define TIM1 Mock_Timer1Access()
#else
#define TIM1 (&mock_tim1)
#endif
#define TIM2 (&mock_tim2)
#define TIM15 (&mock_tim15)
#define TIM16 (&mock_tim16)
#define ADC1 (&mock_adc)
#define DAC1 (&mock_dac)
#define COMP2 (&mock_comp)
#define OPAMP1 (&mock_opamp)
#define DWT (&mock_dwt)
typedef struct { volatile uint32_t CSR; } RCC_TypeDef;
extern RCC_TypeDef mock_rcc;
#define RCC (&mock_rcc)
#define __HAL_RCC_CLEAR_RESET_FLAGS() (RCC->CSR = 0U)

typedef struct { uint32_t Ratio, RightBitShift, TriggeredMode, OversamplingStopReset; } ADC_OversamplingTypeDef;
typedef struct { uint32_t ExternalTrigConv, ExternalTrigConvEdge, DMAContinuousRequests,
    ContinuousConvMode, ScanConvMode, OversamplingMode; ADC_OversamplingTypeDef Oversampling; } ADC_InitTypeDef;
typedef struct DMA_HandleTypeDef DMA_HandleTypeDef;
struct DMA_HandleTypeDef { DMA_Channel_TypeDef *Instance; uint32_t State, Lock;
    void (*XferCpltCallback)(DMA_HandleTypeDef *);
    void (*XferHalfCpltCallback)(DMA_HandleTypeDef *);
    void (*XferErrorCallback)(DMA_HandleTypeDef *); };
typedef struct { ADC_TypeDef *Instance; ADC_InitTypeDef Init; DMA_HandleTypeDef *DMA_Handle; uint32_t State, Lock, ErrorCode; } ADC_HandleTypeDef;
typedef struct { TIM_TypeDef *Instance; uint32_t Channel; } TIM_HandleTypeDef;
typedef struct {
    uint32_t Mode, PowerMode, PowerSupplyRange, NonInvertingInput, InvertingInput, UserTrimming, PgaGain;
} OPAMP_InitTypeDef;
typedef struct { OPAMP_InitTypeDef Init; } OPAMP_HandleTypeDef;
typedef struct { volatile uint32_t ESR, TSR, MCR, MSR, IER; } CAN_TypeDef;
extern CAN_TypeDef mock_can;
#define CAN1 (&mock_can)
typedef enum { HAL_CAN_STATE_RESET = 0U, HAL_CAN_STATE_READY = 1U,
    HAL_CAN_STATE_LISTENING = 2U, HAL_CAN_STATE_ERROR = 5U } HAL_CAN_StateTypeDef;
typedef struct { CAN_TypeDef *Instance; uint32_t ErrorCode; HAL_CAN_StateTypeDef State; } CAN_HandleTypeDef;
typedef struct { uint32_t unused; } DAC_HandleTypeDef;
typedef struct { uint32_t unused; } COMP_HandleTypeDef;
typedef struct { uint32_t Channel, Rank, SamplingTime, SingleDiff, OffsetNumber; } ADC_ChannelConfTypeDef;
typedef struct { uint32_t Pin, Mode, Pull, Speed, Alternate; } GPIO_InitTypeDef;

#define ADC_CR_ADEN 1UL
#define ADC_CR_ADDIS (1UL << 1)
#define ADC_CR_ADSTART (1UL << 2)
#define ADC_CR_ADSTP (1UL << 4)
#define ADC_CR_ADVREGEN (1UL << 28)
#define ADC_CR_DEEPPWD (1UL << 29)
#define ADC_CR_ADCALDIF (1UL << 30)
#define ADC_CR_ADCAL (1UL << 31)
#define ADC_CALFACT_CALFACT_S 0x7FUL
#define ADC_CALFACT_CALFACT_D_Pos 16U
#define ADC_CALFACT_CALFACT_D (0x7FUL << ADC_CALFACT_CALFACT_D_Pos)
#define ADC_ISR_ADRDY 1UL
#define ADC_ISR_EOC (1UL << 2)
#define ADC_ISR_EOS (1UL << 3)
#define ADC_ISR_OVR (1UL << 4)
#define ADC_CFGR_DMAEN 1UL
#define ADC_CHANNEL_5 5U
#define ADC_CHANNEL_6 6U
#define ADC_CHANNEL_8 8U
#define ADC_CHANNEL_VREFINT 0U
#define ADC_REGULAR_RANK_1 1U
#define ADC_SAMPLETIME_12CYCLES_5 12U
#define ADC_SAMPLETIME_47CYCLES_5 47U
#define ADC_SAMPLETIME_247CYCLES_5 247U
#define ADC_SINGLE_ENDED 0U
#define ADC_DIFFERENTIAL_ENDED 1U
#define ADC_OFFSET_NONE 0U
#define ADC_SOFTWARE_START 0U
#define ADC_EXTERNALTRIG_T2_TRGO 11U
#define ADC_EXTERNALTRIGCONVEDGE_RISING 1U
#define ADC_EXTERNALTRIGCONVEDGE_NONE 0U
#define HAL_ADC_STATE_READY 1U
#define HAL_ADC_ERROR_NONE 0U
#define HAL_ADC_ERROR_OVR 2U
#define HAL_ADC_ERROR_DMA 4U
#define HAL_UNLOCKED 0U
#define HAL_DMA_STATE_READY 1U
#define __HAL_DMA_DISABLE(d) ((d)->Instance->CCR &= ~1UL)
#define DMA_CCR_EN 1UL
#define DMA_IT_TC 2UL
#define DMA_IT_HT 4UL
#define DMA_IT_TE 8UL
#define __HAL_DMA_DISABLE_IT(d,b) ((d)->Instance->CCR &= ~(b))
#define __HAL_DMA_CLEAR_FLAG(d,b) ((d)->Instance->events &= ~(b))
#define __HAL_DMA_GET_TC_FLAG_INDEX(d) 1UL
#define __HAL_DMA_GET_HT_FLAG_INDEX(d) 2UL
#define __HAL_DMA_GET_TE_FLAG_INDEX(d) 4UL

#define TIM_CR1_CEN 1UL
#define TIM_CR1_UDIS (1UL << 1)
#define TIM_CR1_ARPE (1UL << 7)
#define TIM_CR2_CCDS (1UL << 3)
#define TIM_CR2_CCPC 1UL
#define TIM_DIER_UIE 1UL
#define TIM_DIER_CC1IE (1UL << 1)
#define TIM_DIER_CC2IE (1UL << 2)
#define TIM_DIER_UDE (1UL << 8)
#define TIM_DIER_CC1DE (1UL << 9)
#define TIM_DIER_CC2DE (1UL << 10)
#define TIM_EGR_UG 1UL
#define TIM_CCER_CC1E 1UL
#define TIM_CCER_CC2E (1UL << 4)
#define TIM_BDTR_MOE (1UL << 15)
#define TIM_CCMR1_OC1M (7UL << 4)
#define TIM_CCMR1_OC1M_Pos 4U
#define TIM_CCMR1_OC2M_Pos 12U
#define TIM_CCMR1_OC1PE (1UL << 3)
#define TIM_CCMR1_OC2PE (1UL << 11)
#define TIM_SR_CC1IF (1UL << 1)
#define TIM_SR_CC2IF (1UL << 2)
#define TIM_OCMODE_TOGGLE (3UL << 4)
#define HAL_TIM_ACTIVE_CHANNEL_1 1UL
#define HAL_TIM_ACTIVE_CHANNEL_2 2UL
#define TIM_OCMODE_FORCED_INACTIVE (4UL << 4)
#define TIM_OCMODE_PWM1 (6UL << 4)
#define DAC_CR_EN1 1UL
#define DAC_CR_TEN1 (1UL << 2)
#define DAC_CR_DMAEN1 (1UL << 12)
#define DAC_CR_DMAUDRIE1 (1UL << 13)
#define DAC_CHANNEL_1 1U
#define DAC_ALIGN_12B_R 0U
#define COMP_CSR_EN 1UL
#define OPAMP_CSR_OPAMPxEN 1UL
#define OPAMP_CSR_OPALPM 2UL
#define OPAMP_CSR_OPAMODE_Pos 2U
#define OPAMP_CSR_OPAMODE (3UL << 2)
#define OPAMP_CSR_PGGAIN (3UL << 4)
#define OPAMP_CSR_PGGAIN_Pos 4U
#define OPAMP_CSR_VMSEL_Pos 8U
#define OPAMP_CSR_VMSEL (3UL << 8)
#define OPAMP_CSR_VPSEL_Pos 10U
#define OPAMP_CSR_VPSEL (1UL << 10)
#define OPAMP_CSR_CALON (1UL << 12)
#define OPAMP_CSR_USERTRIM (1UL << 14)
#define OPAMP1_CSR_OPARANGE (1UL << 31)
#define OPAMP_FOLLOWER_MODE (3UL << 2)
#define OPAMP_PGA_MODE (2UL << 2)
#define COMP_CSR_VALUE (1UL << 30)
#define ADC_IR_RX_NN_Pin 1U
#define ADC_IR_RX_NP_Pin 2U
#define GPIO_MODE_ANALOG_ADC_CONTROL 11U
#define GPIO_MODE_ANALOG 3U
#define GPIO_NOPULL 0U
typedef struct { volatile uint32_t IDR, BSRR, OTYPER, PUPDR, OSPEEDR, MODER, AFR[2]; } GPIO_TypeDef;
extern GPIO_TypeDef mock_gpioa;
#define GPIOA (&mock_gpioa)
#define GPIO_PIN_11 (1UL << 11)
#define GPIO_PIN_6 (1UL<<6)
#define GPIO_PIN_8 (1UL<<8)
#define GPIO_PIN_9 (1UL<<9)
#define GPIO_PIN_12 (1UL<<12)
#define __HAL_RCC_GPIOA_CLK_ENABLE() ((void)0)
typedef struct { volatile uint32_t IDCODE; } DBGMCU_TypeDef;
typedef struct { volatile uint32_t OPTR; } FLASH_TypeDef;
extern DBGMCU_TypeDef mock_dbgmcu;
extern FLASH_TypeDef mock_flash;
extern uint16_t mock_factory_vref;
#define DBGMCU (&mock_dbgmcu)
#define FLASH (&mock_flash)
#define VREFINT_CAL_ADDR (&mock_factory_vref)
#define __HAL_RCC_ADC_FORCE_RESET() (mock_adc.CR=0U)
#define __HAL_RCC_ADC_RELEASE_RESET() ((void)0)
#define __HAL_RCC_ADC_CLK_ENABLE() ((void)0)

typedef struct { volatile uint32_t CR2, SR2; } PWR_TypeDef;
typedef struct { volatile uint32_t CFGR1; } SYSCFG_TypeDef;
extern PWR_TypeDef mock_pwr;
extern SYSCFG_TypeDef mock_syscfg;
#define PWR (&mock_pwr)
#define SYSCFG (&mock_syscfg)
#define PWR_CR2_PLS (7UL<<1)
#define PWR_PVDLEVEL_6 (6UL<<1)
#define PWR_CR2_PVDE 1UL
#define PWR_CR2_PVME4 (1UL<<7)
#define PWR_SR2_PVDO (1UL<<11)
#define PWR_SR2_PVMO4 (1UL<<15)
#define SYSCFG_CFGR1_BOOSTEN (1UL<<8)
#define __HAL_RCC_PWR_CLK_ENABLE() ((void)0)
#define __HAL_RCC_SYSCFG_CLK_ENABLE() ((void)0)

typedef struct { uint32_t FilterBank, FilterMode, FilterScale, FilterFIFOAssignment,
    FilterIdHigh, FilterMaskIdHigh, FilterMaskIdLow, FilterActivation, SlaveStartFilterBank; } CAN_FilterTypeDef;
typedef struct { uint32_t StdId, IDE, RTR, DLC, TransmitGlobalTime; } CAN_TxHeaderTypeDef;
typedef struct { uint32_t StdId, IDE, RTR, DLC; } CAN_RxHeaderTypeDef;
#define CAN_FILTERMODE_IDMASK 0U
#define CAN_FILTERSCALE_32BIT 1U
#define CAN_FILTER_FIFO0 0U
#define CAN_RX_FIFO0 0U
#define CAN_ID_STD 0U
#define CAN_RTR_DATA 0U
#define CAN_ESR_BOFF (1UL << 2)
#define CAN_MCR_INRQ 1UL
#define CAN_MCR_SLEEP 2UL
#define CAN_MSR_INAK 1UL
#define CAN_MSR_SLAK 2UL
#define CAN_TSR_TXOK0 (1UL << 1)
#define CAN_TSR_RQCP0 1UL
#define CAN_TSR_ABRQ0 (1UL << 7)
#define CAN_IT_RX_FIFO0_MSG_PENDING 1UL
#define CAN_IT_RX_FIFO0_OVERRUN 2UL
#define CAN_IT_ERROR 4UL
#define CAN_IT_BUSOFF 8UL
#define CAN_IT_LAST_ERROR_CODE 16UL
#define CAN_IT_ERROR_PASSIVE 32UL
#define CAN_IT_ERROR_WARNING 64UL
#define HAL_CAN_ERROR_NONE 0UL
#define HAL_CAN_ERROR_RX_FOV0 1UL

uint32_t HAL_GetTick(void);
void HAL_TIM_OC_DelayElapsedCallback(TIM_HandleTypeDef *timer);
void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *can);
HAL_StatusTypeDef HAL_OPAMP_Start(OPAMP_HandleTypeDef *opamp);
HAL_StatusTypeDef HAL_ADC_Init(ADC_HandleTypeDef *adc);
HAL_StatusTypeDef HAL_ADC_ConfigChannel(ADC_HandleTypeDef *adc, ADC_ChannelConfTypeDef *config);
HAL_StatusTypeDef HAL_ADC_Start_DMA(ADC_HandleTypeDef *adc, uint32_t *buffer, uint32_t length);
HAL_StatusTypeDef HAL_DAC_SetValue(DAC_HandleTypeDef *dac, uint32_t channel, uint32_t alignment, uint32_t value);
HAL_StatusTypeDef HAL_DAC_Start(DAC_HandleTypeDef *dac, uint32_t channel);
void HAL_GPIO_Init(void *port, GPIO_InitTypeDef *config);
HAL_StatusTypeDef HAL_DMA_Start_IT(DMA_HandleTypeDef *dma, uintptr_t source, uintptr_t destination, uint32_t length);
HAL_StatusTypeDef HAL_CAN_ConfigFilter(CAN_HandleTypeDef *can, CAN_FilterTypeDef *filter);
HAL_StatusTypeDef HAL_CAN_Start(CAN_HandleTypeDef *can);
HAL_StatusTypeDef HAL_CAN_ActivateNotification(CAN_HandleTypeDef *can, uint32_t mask);
uint32_t HAL_CAN_IsTxMessagePending(CAN_HandleTypeDef *can, uint32_t mailbox);
HAL_StatusTypeDef HAL_CAN_AbortTxRequest(CAN_HandleTypeDef *can, uint32_t mailbox);
uint32_t HAL_CAN_GetTxMailboxesFreeLevel(CAN_HandleTypeDef *can);
HAL_StatusTypeDef HAL_CAN_AddTxMessage(CAN_HandleTypeDef *can, CAN_TxHeaderTypeDef *header, const uint8_t data[], uint32_t *mailbox);
uint32_t HAL_CAN_GetRxFifoFillLevel(CAN_HandleTypeDef *can, uint32_t fifo);
HAL_StatusTypeDef HAL_CAN_GetRxMessage(CAN_HandleTypeDef *can, uint32_t fifo, CAN_RxHeaderTypeDef *header, uint8_t data[]);
uint32_t HAL_CAN_GetError(CAN_HandleTypeDef *can);

#endif
