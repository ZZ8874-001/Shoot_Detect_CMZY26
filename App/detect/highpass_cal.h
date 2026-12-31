#ifndef APP_HIGHPASS_CAL_H
#define APP_HIGHPASS_CAL_H

#include "startup_cal.h"
#define HPCAL_MIN_R2_PPM 900000U

/* 正向/反向指光强阶跃，不能用它推断差分 ADC 的符号。 */
typedef enum { HPCAL_LIGHT_ON = 0, HPCAL_LIGHT_OFF, HPCAL_DIRECTIONS } hpcal_direction_t;
typedef enum {
    HPCAL_IDLE = 0, HPCAL_COLLECTING, HPCAL_FITTING, HPCAL_COMPLETE,
    HPCAL_FAILED, HPCAL_CANCELLED
} hpcal_status_t;
typedef enum {
    HPCAL_REASON_NONE = 0, HPCAL_REASON_INVALID, HPCAL_REASON_EDGE,
    HPCAL_REASON_GAP, HPCAL_REASON_CLIPPING, HPCAL_REASON_CONDITION,
    HPCAL_REASON_TIMEOUT, HPCAL_REASON_NO_RESPONSE, HPCAL_REASON_RANGE,
    HPCAL_REASON_MODEL, HPCAL_REASON_NOT_SETTLED, HPCAL_REASON_BASELINE,
    HPCAL_REASON_CANCELLED
} hpcal_reason_t;

typedef struct {
    uint32_t observation_ms, blank_us, tau_min_us, tau_max_us;
    /* tau_spread_percent=0默认允许早/晚段不同；10..40显式启用严格偏差检查。 */
    uint32_t min_amplitude_codes, min_snr, residual_percent, tau_spread_percent;
} hpcal_config_t;

typedef struct {
    uint32_t job_id, direction, reason, tau_us, corner_millihz;
    /* alpha=exp(-1/(fs*tau))；分别保存差值，避免 float 将接近1的值舍入成1。 */
    uint32_t alpha_q31, one_minus_alpha_q31;
    int32_t amplitude_q16;
    uint32_t baseline_q16, fit_rms_q8, r2_ppm, noise_q8;
    /* 早/晚段τ按本次桶均值峰谷归一化的80/40/20%交叉点计算；minimum/maximum仍为原始码极值。 */
    uint32_t tau_early_us, tau_late_us, bins, samples, minimum, maximum;
    uint32_t edge_width_samples, precondition_generation;
    uint64_t edge_before, edge_after;
    hpcal_config_t config;
    startup_cal_context_t context;
} hpcal_result_t;

typedef struct {
    uint32_t status, reason, valid, job_id, direction, fitted_mask;
    uint32_t elapsed_ms, samples, bins, fit_evaluations;
    uint32_t loaded_from_flash;
    hpcal_result_t forward, reverse;
} hpcal_metrics_t;
extern volatile hpcal_metrics_t s_hpcal;
/* 调试配置在 Begin 时锁定；修改后用命令15 arg0=1应用。 */
extern volatile hpcal_config_t s_hpcal_config;

void HpCal_Defaults(hpcal_config_t *config);
bool HpCal_ValidateConfig(const hpcal_config_t *config);
void HpCal_Init(void);
bool HpCal_Begin(const hpcal_config_t *config, const startup_cal_context_t *context);
/* 在连续流中标记光源阶跃，统计回调不控制外设。 */
bool HpCal_StartDirection(hpcal_direction_t direction, uint64_t edge_before, uint64_t edge_after,
                         const startup_cal_result_t *precondition, uint32_t now_ms);
void HpCal_AddStats(const driver_sample_stats_t *stats);
/* 每次只处理4个拟合点；摘要回调内不拟合、不操作外设。 */
void HpCal_Service(uint32_t now_ms, const startup_cal_context_t *current, bool conditions_ok);
void HpCal_Fail(hpcal_reason_t reason);
void HpCal_Cancel(hpcal_reason_t reason);
bool HpCal_Commit(const startup_cal_context_t *current, bool conditions_ok);
/* 历史结果可读；仅 valid=1 且 job_id 匹配时才是一对当前可用参数。 */
bool HpCal_GetResult(hpcal_direction_t direction, hpcal_result_t *result);
void HpCal_UseStored(const hpcal_result_t *forward,const hpcal_result_t *reverse,
                     const startup_cal_context_t *qualified_current);

#endif
