#ifndef APP_STARTUP_CAL_H
#define APP_STARTUP_CAL_H

#include "driver_logic.h"
#include "startup_config.h"

typedef enum {
    STARTUP_CAL_DARK = 0,
    STARTUP_CAL_LIGHT,
    STARTUP_CAL_PHASE_COUNT
} startup_cal_phase_t;

typedef enum {
    STARTUP_CAL_IDLE = 0,
    STARTUP_CAL_COLLECTING,
    STARTUP_CAL_CANDIDATE,
    STARTUP_CAL_VALID,
    STARTUP_CAL_FAILED,
    STARTUP_CAL_CANCELLED
} startup_cal_status_t;

typedef enum {
    STARTUP_CAL_REASON_NONE = 0,
    STARTUP_CAL_REASON_CLIPPING,
    STARTUP_CAL_REASON_GAP,
    STARTUP_CAL_REASON_DRIFT,
    STARTUP_CAL_REASON_NOISE_CHANGE,
    STARTUP_CAL_REASON_CONDITION,
    STARTUP_CAL_REASON_TIMEOUT,
    STARTUP_CAL_REASON_CANCELLED,
    STARTUP_CAL_REASON_INVALID
} startup_cal_reason_t;

#define STARTUP_CAL_SOURCE_BOOT 1U       /* 启动空管约定 */
#define STARTUP_CAL_SOURCE_CONFIRMED 2U  /* 显式确认空管 */

typedef struct {
    uint32_t source; /* STARTUP_CAL_SOURCE_* */
    uint32_t segment;
    uint32_t config_generation;
    uint32_t power_generation;
    uint32_t adc_generation;
    uint32_t vdda_mv;
    uint32_t reference_mv;
    uint32_t sample_hz;
    uint32_t resolution_bits;
    uint32_t oversampling_ratio;
    uint32_t oversampling_shift;
    uint32_t sample_cycles_x10;
    uint32_t channel, differential, zero_code;
    uint32_t phase, emitter_enabled, emitter_period_us, emitter_high_us;
} startup_cal_context_t;

typedef struct {
    uint64_t variance_q16;
    uint64_t first;
    uint32_t job_id;
    uint32_t generation;
    uint32_t baseline_q16;
    uint32_t rms_q8;
    uint32_t minimum;
    uint32_t maximum;
    uint32_t count;
    uint32_t elapsed_ms;
    startup_cal_context_t context;
} startup_cal_result_t;

typedef struct {
    uint32_t status;
    uint32_t reason;
    uint32_t valid;
    uint32_t job_id;
    uint32_t generation;
    uint32_t windows;
    uint32_t accepted_points;
    uint32_t resets;
    uint32_t elapsed_ms;
    uint32_t baseline_q16;
    uint32_t rms_q8;
    uint32_t minimum;
    uint32_t maximum;
    uint32_t phase;
} startup_cal_metrics_t;

extern volatile startup_cal_metrics_t s_cal;
void StartupCal_Init(void);
bool StartupCal_Request(const startup_config_t *config, const startup_cal_context_t *context,
                        bool empty_confirmed, uint32_t now_ms);
void StartupCal_AddStats(const driver_sample_stats_t *stats);
/* 只能在主循环发布结果；本函数复核当前工况，ISR/摘要回调不提交结果。 */
void StartupCal_Service(uint32_t now_ms, const startup_cal_context_t *current, bool conditions_ok);
void StartupCal_Cancel(startup_cal_reason_t reason);
void StartupCal_Fail(startup_cal_reason_t reason);
startup_cal_status_t StartupCal_GetStatus(void);
/* 返回最近成功结果，是否仍适用须同时检查s_cal.valid。 */
bool StartupCal_GetResult(startup_cal_result_t *result);
/* 分别保留最近成功暗场/有光结果；是否适用于当前工况仍由valid及上下文判定。 */
bool StartupCal_GetResultForPhase(startup_cal_phase_t phase, startup_cal_result_t *result);

#endif
