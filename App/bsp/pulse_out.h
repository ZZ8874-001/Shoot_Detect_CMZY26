#ifndef APP_PULSE_OUT_H
#define APP_PULSE_OUT_H

#include "board.h"

typedef enum {
    PULSE_EXIT = 0,   /* PA8 / TIM1_CH1 / X1.3 */
    PULSE_CENTER = 1  /* PA9 / TIM1_CH2 / X1.4 */
} pulse_channel_t;

void PulseOut_Init(void);
board_result_t PulseOut_Schedule(pulse_channel_t channel, uint64_t tick_rise);
void PulseOut_Service(void);
void PulseOut_CancelAll(void);
bool PulseOut_IsIdle(void);
void PulseOut_OnCompare(uint32_t hal_active_channel);

typedef struct {
    uint32_t scheduled;
    uint32_t risen;
    uint32_t completed;
    uint32_t late;
    uint32_t conflicts;
    uint32_t dropped;
    uint32_t errors;
    uint32_t queue_peak;
} pulse_out_metrics_t;

extern volatile pulse_out_metrics_t s_pulse;

#endif
