#include "analog_out.h"

typedef struct {
    uint32_t settle_deadline;
    uint32_t comparator_deadline;
    bool initialized;
} analog_out_private_t;
static analog_out_private_t s_analog_private;
volatile analog_out_metrics_t s_analog;

board_result_t AnalogOut_Init(void)
{
    if (s_analog_private.initialized && (DAC1->CR & DAC_CR_EN1) != 0U) return BOARD_OK;
    CLEAR_BIT(DAC1->CR, DAC_CR_DMAEN1 | DAC_CR_DMAUDRIE1 | DAC_CR_TEN1);
    uint32_t code = s_analog_private.initialized ? s_analog.dac_code : BOARD_DAC_INIT_CODE;
    if ((HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R, code) != HAL_OK) ||
        (HAL_DAC_Start(&hdac1, DAC_CHANNEL_1) != HAL_OK)) {
        return BOARD_ERROR;
    }
    s_analog.dac_code = code;
    s_analog_private.settle_deadline = HAL_GetTick() + BOARD_DAC_SETTLE_MS;
    s_analog_private.initialized = true;
    return BOARD_OK;
}

board_result_t AnalogOut_SetThreshold(uint16_t code)
{
    if (code > BOARD_DAC_MAX_CODE) {
        return BOARD_INVALID;
    }
    if (!s_analog_private.initialized) {
        return BOARD_NOT_READY;
    }
    /* 无触发模式下写 DHR 即由硬件更新 DOR，不等待模拟建立。 */
    if (HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R, code) != HAL_OK) {
        return BOARD_ERROR;
    }
    s_analog.dac_code = code;
    ++s_analog.dac_updates;
    s_analog_private.settle_deadline = HAL_GetTick() + BOARD_DAC_SETTLE_MS;
    return BOARD_OK;
}

bool AnalogOut_ThresholdSettled(void)
{
    return s_analog_private.initialized && ((DAC1->CR & DAC_CR_EN1) != 0U) &&
           Board_DeadlineReached(HAL_GetTick(), s_analog_private.settle_deadline);
}

board_result_t AnalogOut_EnableComparator(bool enabled)
{
    if (!enabled) {
        CLEAR_BIT(COMP2->CSR, COMP_CSR_EN);
        s_analog.comparator_enabled = 0U;
        return BOARD_OK;
    }
    if (!s_analog_private.initialized) {
        return BOARD_NOT_READY;
    }
    if (!AnalogOut_ThresholdSettled()) return BOARD_BUSY;
    if (s_analog.comparator_enabled != 0U) return BOARD_OK;
    /* 启动/建立分离，避免 HAL_COMP_Start 内的延时循环进入主循环。 */
    SET_BIT(COMP2->CSR, COMP_CSR_EN);
    s_analog_private.comparator_deadline = HAL_GetTick() + BOARD_DAC_SETTLE_MS;
    s_analog.comparator_enabled = 1U;
    return BOARD_OK;
}

board_result_t AnalogOut_ReadComparator(bool *high)
{
    if ((high == NULL) || (s_analog.comparator_enabled == 0U)) {
        return BOARD_NOT_READY;
    }
    if (!AnalogOut_ThresholdSettled() ||
        !Board_DeadlineReached(HAL_GetTick(), s_analog_private.comparator_deadline)) {
        return BOARD_BUSY;
    }
    *high = (COMP2->CSR & COMP_CSR_VALUE) != 0U;
    return BOARD_OK;
}
