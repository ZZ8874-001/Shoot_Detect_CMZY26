#ifndef APP_ANALOG_OUT_H
#define APP_ANALOG_OUT_H

#include "board.h"

board_result_t AnalogOut_Init(void);
board_result_t AnalogOut_SetThreshold(uint16_t code);
bool AnalogOut_ThresholdSettled(void);
board_result_t AnalogOut_EnableComparator(bool enabled);
board_result_t AnalogOut_ReadComparator(bool *high);
typedef struct {
    uint32_t dac_code;
    uint32_t dac_updates;
    uint32_t comparator_enabled;
} analog_out_metrics_t;

extern volatile analog_out_metrics_t s_analog;

#endif
