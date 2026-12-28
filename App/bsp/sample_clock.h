#ifndef APP_SAMPLE_CLOCK_H
#define APP_SAMPLE_CLOCK_H

#include "board.h"

void SampleClock_Prepare(void);
void SampleClock_Start(void);
void SampleClock_Stop(void);
bool SampleClock_IsRunning(void);
uint64_t SampleClock_CachedTicks(void);
/* 只允许主循环调用；progress 可为 DMA CNDTR，和 CNT 在同一快照内读取。 */
board_result_t SampleClock_Capture(uint64_t *ticks,
    const volatile uint32_t *progress, uint32_t *value);

#endif
