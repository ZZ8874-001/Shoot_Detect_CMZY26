#include "analog_out.h"

static uint32_t s_settle_deadline;
static uint32_t s_comp_deadline;
static bool s_initialized;
volatile uint32_t s_dac_code;
volatile uint32_t s_dac_updates;
volatile uint32_t s_comp_enabled;

board_result_t AnalogOut_Init(void)
{
    CLEAR_BIT(DAC1->CR, DAC_CR_DMAEN1 | DAC_CR_DMAUDRIE1 | DAC_CR_TEN1);
    if ((HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R, 2048U) != HAL_OK) ||
        (HAL_DAC_Start(&hdac1, DAC_CHANNEL_1) != HAL_OK)) {
        return BOARD_ERROR;
    }
    s_dac_code = 2048U;
    s_settle_deadline = HAL_GetTick() + 1U;
    s_initialized = true;
    return BOARD_OK;
}

board_result_t AnalogOut_SetThreshold(uint16_t code)
{
    if (code > 4095U) {
        return BOARD_INVALID;
    }
    if (!s_initialized) {
        return BOARD_NOT_READY;
    }
    /* 无触发模式下写 DHR 即由硬件更新 DOR，不等待模拟建立。 */
    if (HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R, code) != HAL_OK) {
        return BOARD_ERROR;
    }
    s_dac_code = code;
    ++s_dac_updates;
    s_settle_deadline = HAL_GetTick() + 1U;
    return BOARD_OK;
}

bool AnalogOut_ThresholdSettled(void)
{
    return s_initialized && Board_DeadlineReached(HAL_GetTick(), s_settle_deadline);
}

board_result_t AnalogOut_EnableComparator(bool enabled)
{
    if (!s_initialized) {
        return BOARD_NOT_READY;
    }
    if (enabled) {
        /* 启动/建立分离，避免 HAL_COMP_Start 内的延时循环进入主循环。 */
        SET_BIT(COMP2->CSR, COMP_CSR_EN);
        s_comp_deadline = HAL_GetTick() + 1U;
        s_comp_enabled = 1U;
    } else {
        CLEAR_BIT(COMP2->CSR, COMP_CSR_EN);
        s_comp_enabled = 0U;
    }
    return BOARD_OK;
}

board_result_t AnalogOut_ReadComparator(bool *high)
{
    if ((high == NULL) || (s_comp_enabled == 0U)) {
        return BOARD_NOT_READY;
    }
    if (!AnalogOut_ThresholdSettled() ||
        !Board_DeadlineReached(HAL_GetTick(), s_comp_deadline)) {
        return BOARD_BUSY;
    }
    *high = (COMP2->CSR & COMP_CSR_VALUE) != 0U;
    return BOARD_OK;
}
