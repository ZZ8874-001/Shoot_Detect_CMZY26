#ifndef APP_BOARD_LED_H
#define APP_BOARD_LED_H

#include "board.h"

void BoardLed_Init(void);
void BoardLed_SetStatus(bool on);
void BoardLed_ConfirmEvent(void);
void BoardLed_Service(void);

#endif
