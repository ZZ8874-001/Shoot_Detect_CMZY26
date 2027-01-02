#ifndef APP_PULSE_OUT_H
#define APP_PULSE_OUT_H

#include "board.h"

typedef enum {
    PULSE_EXIT = 0,   /* PA8 / TIM1_CH1 / X1.3 */
    PULSE_CENTER = 1  /* PA9 / TIM1_CH2 / X1.4 */
} pulse_channel_t;

void PulseOut_Init(void);
/* tick_rise 一律使用 SampleClock 的全局累计tick；驱动按当前段基数换算CCR和DMA下降值。
 * 调用方不得预先截断为uint16或减去基数，队列中的旧时钟代次不能在新段布防。 */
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
    uint32_t completed;   /* 两次比较都完成并确认下降DMA装载 */
    uint32_t late;        /* 预约时或布防时已过期为晚 */
    uint32_t conflicts;
    uint32_t dropped;
    uint32_t errors;      /* DMA错误/超时或驱动异常退出 */
    uint32_t queue_peak;
    uint32_t arm_failed;  /* 预约后布防失败：代次失效或HAL DMA启动失败 */
    uint32_t arm_late;    /* 布防时全局提前量或装载后剩余裕量不足 */
    uint32_t dma_errors;  /* DMA错误回调/超时/CNDTR未清 */
    uint32_t stale;       /* 跨段代次变化被丢弃的排队或已布防脉冲 */
} pulse_out_metrics_t;

extern volatile pulse_out_metrics_t s_pulse;

#endif
