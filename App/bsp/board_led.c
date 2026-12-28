#include "board_led.h"

static uint32_t s_shoot_deadline;
static bool s_shoot_on;

void BoardLed_Init(void)
{
    HAL_GPIO_WritePin(GPIOB, IND_STAT_Pin | IND_SHOOT_Pin, GPIO_PIN_RESET);
    s_shoot_on = false;
}

void BoardLed_SetStatus(bool on)
{
    HAL_GPIO_WritePin(IND_STAT_GPIO_Port, IND_STAT_Pin, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

void BoardLed_ConfirmEvent(void)
{
    HAL_GPIO_WritePin(IND_SHOOT_GPIO_Port, IND_SHOOT_Pin, GPIO_PIN_SET);
    s_shoot_deadline = HAL_GetTick() + 200U;
    s_shoot_on = true;
}

void BoardLed_Service(void)
{
    if (s_shoot_on && Board_DeadlineReached(HAL_GetTick(), s_shoot_deadline)) {
        HAL_GPIO_WritePin(IND_SHOOT_GPIO_Port, IND_SHOOT_Pin, GPIO_PIN_RESET);
        s_shoot_on = false;
    }
}
