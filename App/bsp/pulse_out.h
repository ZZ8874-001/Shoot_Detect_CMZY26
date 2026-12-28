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
void PulseOut_OnCompare(uint32_t hal_active_channel);

extern volatile uint32_t s_pulse_scheduled;
extern volatile uint32_t s_pulse_risen;
extern volatile uint32_t s_pulse_completed;
extern volatile uint32_t s_pulse_late;
extern volatile uint32_t s_pulse_conflicts;
extern volatile uint32_t s_pulse_dropped;
extern volatile uint32_t s_pulse_errors;
extern volatile uint32_t s_pulse_queue_peak;

#endif
