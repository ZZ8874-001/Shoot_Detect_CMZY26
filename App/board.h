#ifndef APP_BOARD_H
#define APP_BOARD_H

#include "main.h"
#include <stdbool.h>
#include <stdint.h>

/* 手写代码只从此处引用 CubeMX 句柄；物理输出编号以原理图为准。 */
extern ADC_HandleTypeDef hadc1;
extern DMA_HandleTypeDef hdma_adc1;
extern CAN_HandleTypeDef hcan1;
extern COMP_HandleTypeDef hcomp2;
extern DAC_HandleTypeDef hdac1;
extern OPAMP_HandleTypeDef hopamp1;
extern TIM_HandleTypeDef htim1;
extern TIM_HandleTypeDef htim2;
extern TIM_HandleTypeDef htim15;
extern TIM_HandleTypeDef htim16;
extern DMA_HandleTypeDef hdma_tim1_ch1;
extern DMA_HandleTypeDef hdma_tim1_ch2;

#define BOARD_CORE_HZ             80000000UL
#define BOARD_SAMPLE_HZ           100000UL
#define BOARD_TICK_US             10UL
#define BOARD_ADC_RING_SIZE       8192UL
#define BOARD_ADC_SLICE_SIZE      64UL
#define BOARD_ADC_READ_GUARD      32UL
#define BOARD_PULSE_DEPTH         8U
#define BOARD_PULSE_WIDTH_TICKS   5UL
#define BOARD_PULSE_LEAD_TICKS    3UL
#define BOARD_PULSE_MAX_FUTURE    5000UL
#define BOARD_CAN_QUEUE_SIZE      16U
#define BOARD_CAN_TX_TIMEOUT_MS   100UL
#define BOARD_CAN_START_TIMEOUT_MS 1000UL
#define BOARD_POWER_TIMEOUT_MS     2000UL
#define BOARD_CLOCK_TIMEOUT_MS     1000UL
#define BOARD_CLOCK_PROBE_MS       10UL
#define BOARD_BOOT_SAMPLE_MS       20UL
#define BOARD_ANALOG_SETTLE_US     100UL
#define BOARD_ADC_TIMEOUT_MS      10UL
#define BOARD_CLOCK_STALL_MS      2UL
#define BOARD_ADC_POLL_BUDGET_US   250UL
#define BOARD_ADC_DIAG_POINTS      32UL
/* CH5差分正端PA0=源端参考，负端PA1=TIA；DMA保留零差分为2048的原始编码。 */
#define BOARD_ADC_STREAM_CHANNEL   ADC_CHANNEL_5
#define BOARD_ADC_STREAM_NUMBER    5UL
#define BOARD_ADC_ZERO_CODE        2048UL
#define BOARD_ADC_COMMON_MODE_MV   180UL

/* 本板VDDA/VREF+由VDD的3.3V经L9供给，不是可独立断电的电源域。
 * 独立模拟电源变体才需把PVM4作为ADC粗测前置门。 */
#ifndef BOARD_VDDA_INDEPENDENT
#define BOARD_VDDA_INDEPENDENT 0
#endif
#if (BOARD_VDDA_INDEPENDENT != 0) && (BOARD_VDDA_INDEPENDENT != 1)
#error "BOARD_VDDA_INDEPENDENT must be 0 or 1"
#endif

typedef enum {
    BOARD_OK = 0,
    BOARD_BUSY,
    BOARD_INVALID,
    BOARD_NOT_READY,
    BOARD_EXPIRED,
    BOARD_FULL,
    BOARD_CONFLICT,
    BOARD_ERROR
} board_result_t;

enum {
    BOARD_CONFIG_CLOCK = 1UL << 0,
    BOARD_CONFIG_ADC = 1UL << 1,
    BOARD_CONFIG_ADC_DMA = 1UL << 2,
    BOARD_CONFIG_TIM2 = 1UL << 3,
    BOARD_CONFIG_CASCADE = 1UL << 4,
    BOARD_CONFIG_PULSE_DMA = 1UL << 5,
    BOARD_CONFIG_CAN = 1UL << 6,
    BOARD_CONFIG_FLASH = 1UL << 7,
    BOARD_CONFIG_PWM = 1UL << 8
};

#define BOARD_CONFIG_ADC_CORE (BOARD_CONFIG_CLOCK | BOARD_CONFIG_FLASH | BOARD_CONFIG_ADC)
#define BOARD_CONFIG_ACQUISITION (BOARD_CONFIG_ADC_CORE | BOARD_CONFIG_ADC | BOARD_CONFIG_ADC_DMA | \
                                  BOARD_CONFIG_TIM2 | BOARD_CONFIG_CASCADE)

typedef enum {
    BOARD_BOOT_RESET = 1, BOARD_BOOT_HAL, BOARD_BOOT_CLOCK, BOARD_BOOT_GPIO,
    BOARD_BOOT_DMA, BOARD_BOOT_OPAMP, BOARD_BOOT_ADC, BOARD_BOOT_CAN,
    BOARD_BOOT_TIM1, BOARD_BOOT_TIM2, BOARD_BOOT_COMP, BOARD_BOOT_DAC,
    BOARD_BOOT_LPTIM, BOARD_BOOT_TIM15, BOARD_BOOT_TIM16, BOARD_BOOT_APP
} board_boot_stage_t;

typedef struct {
    uint32_t early_valid, reset_csr, revision_id, flash_optr;
    uint32_t stage, completed_mask, failed_mask, failure_stage, failures;
    uint32_t failure_rcc_csr, failure_pwr_sr2, failure_adc_cr, failure_adc_isr;
    uint32_t failure_can_error, failure_can_state, failure_can_mcr, failure_can_msr;
} board_boot_metrics_t;
extern volatile board_boot_metrics_t s_board;

uint32_t Board_CheckConfiguration(void);
void Board_InitRuntime(void);
void Board_EmergencyOutputsLow(void);
void Board_EarlyInit(void);
void Board_BootMark(board_boot_stage_t stage);
void Board_BootComplete(board_boot_stage_t stage);
bool Board_HandleInitFailure(void);
void Board_EmitterPinLow(void);
void Board_EmitterPinAlternate(void);
void Board_PulsePinsLow(void);
void Board_PulsePinsAlternate(void);
uint32_t Board_VrefintCalibration(void);
void Board_ResetAdc(void);

static inline uint32_t Board_IrqSave(void)
{
    uint32_t saved = __get_PRIMASK();
    __disable_irq();
    __DMB();
    return saved;
}

static inline void Board_IrqRestore(uint32_t saved)
{
    __DMB();
    __set_PRIMASK(saved);
}

static inline bool Board_DeadlineReached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

#endif
