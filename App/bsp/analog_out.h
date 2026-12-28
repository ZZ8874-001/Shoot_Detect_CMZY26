#ifndef APP_ANALOG_OUT_H
#define APP_ANALOG_OUT_H

#include "board.h"

board_result_t AnalogOut_Init(void);
board_result_t AnalogOut_SetThreshold(uint16_t code);
bool AnalogOut_ThresholdSettled(void);
board_result_t AnalogOut_EnableComparator(bool enabled);
board_result_t AnalogOut_ReadComparator(bool *high);
extern volatile uint32_t s_dac_code;
extern volatile uint32_t s_dac_updates;
extern volatile uint32_t s_comp_enabled;

#endif
