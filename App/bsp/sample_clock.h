#ifndef APP_SAMPLE_CLOCK_H
#define APP_SAMPLE_CLOCK_H

#include "board.h"

void SampleClock_Prepare(void);
void SampleClock_Start(void);
void SampleClock_Stop(void);
bool SampleClock_IsRunning(void);
uint64_t SampleClock_CachedTicks(void);
board_result_t SampleClock_ProbeRequest(void);
board_result_t SampleClock_ProbePoll(void);
bool SampleClock_IsQualified(void);
void SampleClock_Invalidate(void);
typedef enum {
    SAMPLE_CLOCK_PROBE_IDLE = 0,
    SAMPLE_CLOCK_PROBE_RUNNING,
    SAMPLE_CLOCK_PROBE_QUALIFIED,
    SAMPLE_CLOCK_PROBE_TIMEOUT
} sample_clock_probe_state_t;

typedef struct {
    uint32_t probe_state; /* sample_clock_probe_state_t */
    uint32_t probe_ticks, probe_ms, consecutive, timeouts, elapsed_ms;
} sample_clock_metrics_t;
extern volatile sample_clock_metrics_t s_clock;
/* 只允许主循环调用；progress 可为 DMA CNDTR，和 CNT 在同一快照内读取。 */
board_result_t SampleClock_Capture(uint64_t *ticks,
    const volatile uint32_t *progress, uint32_t *value);

#endif
