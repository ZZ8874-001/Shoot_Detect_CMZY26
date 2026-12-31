#include "board_led.h"

typedef struct {
    uint32_t shoot_deadline;
    bool shoot_on;
} board_led_state_t;
static board_led_state_t s_board_led;

void BoardLed_Init(void)
{
    HAL_GPIO_WritePin(GPIOB, IND_STAT_Pin | IND_SHOOT_Pin, GPIO_PIN_RESET);
    s_board_led.shoot_on = false;
}

void BoardLed_SetStatus(bool on)
{
    HAL_GPIO_WritePin(IND_STAT_GPIO_Port, IND_STAT_Pin, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

void BoardLed_ConfirmEvent(void)
{
    HAL_GPIO_WritePin(IND_SHOOT_GPIO_Port, IND_SHOOT_Pin, GPIO_PIN_SET);
    s_board_led.shoot_deadline = HAL_GetTick() + BOARD_LED_CONFIRM_MS;
    s_board_led.shoot_on = true;
}

void BoardLed_Service(void)
{
    if (s_board_led.shoot_on &&
        Board_DeadlineReached(HAL_GetTick(), s_board_led.shoot_deadline)) {
        HAL_GPIO_WritePin(IND_SHOOT_GPIO_Port, IND_SHOOT_Pin, GPIO_PIN_RESET);
        s_board_led.shoot_on = false;
    }
}
