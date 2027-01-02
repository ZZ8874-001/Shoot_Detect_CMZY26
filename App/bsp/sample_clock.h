#ifndef APP_SAMPLE_CLOCK_H
#define APP_SAMPLE_CLOCK_H

#include "board.h"

void SampleClock_Prepare(void);
void SampleClock_Start(void);
void SampleClock_Stop(void);
bool SampleClock_IsRunning(void);
uint64_t SampleClock_CachedTicks(void);
/* 以下状态读写均由主循环调用。Prepare 在硬件清零时原子保存基数 B 并递增代次；
 * 全局 tick 跨段保留，但不包含停钟期间的墙上时间，不能当作自由运行RTC。 */
uint64_t SampleClock_BaseTicks(void);
uint32_t SampleClock_Generation(void);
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
typedef struct {
    uint64_t ticks;      /* 跨段累计全局 tick */
    uint64_t base;       /* 本段硬件清零时的全局基数 B */
    uint32_t generation; /* 每次 Prepare 清零递增，0 保留无效 */
    uint16_t local;      /* 本次真实TIM1 CNT；等于 (ticks - base) mod 65536 */
} sample_clock_snapshot_t;
/* 只允许主循环调用；progress 可为 DMA CNDTR，和 CNT 在同一快照内读取。 */
board_result_t SampleClock_Capture(uint64_t *ticks,
    const volatile uint32_t *progress, uint32_t *value);
board_result_t SampleClock_CaptureSnapshot(sample_clock_snapshot_t *snapshot,
    const volatile uint32_t *progress, uint32_t *value);

#endif
