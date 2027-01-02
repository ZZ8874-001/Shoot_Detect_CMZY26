#ifndef APP_PULSE_OUT_H
#define APP_PULSE_OUT_H

#include "board.h"

typedef enum {
    PULSE_EXIT = 0,   /* PA8 / TIM1_CH1 / X1.3 */
    PULSE_CENTER = 1  /* PA9 / TIM1_CH2 / X1.4 */
} pulse_channel_t;

void PulseOut_Init(void);
board_result_t PulseOut_Schedule(pulse_channel_t channel, uint64_t tick_rise);
/* 事务式核验并预约离开/中心两通道：先核验两路再分别提交，成功通道位掩码
 * bit0=EXIT、bit1=CENTER；单路过期/满/冲突不清除其它弹丸已预约脉冲。 */
board_result_t PulseOut_SchedulePair(uint64_t exit_tick, uint64_t center_tick,
                                     uint32_t *scheduled_mask);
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
