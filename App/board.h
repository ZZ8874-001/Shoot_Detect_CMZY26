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
#define BOARD_ADC_TIMEOUT_MS      10UL
#define BOARD_CLOCK_STALL_MS      2UL
#define BOARD_ADC_POLL_BUDGET_US   250UL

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

uint32_t Board_CheckConfiguration(void);
void Board_InitRuntime(void);
void Board_EmergencyOutputsLow(void);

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
