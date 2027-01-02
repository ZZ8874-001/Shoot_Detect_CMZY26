#include "startup_config.h"
#include <stddef.h>

/* 校验范围（仅 StartupConfig_Validate 使用）；默认值只在 StartupConfig_Defaults。 */
#define CFG_VDDA_MIN_MV_FLOOR      2500U
#define CFG_VDDA_MAX_MV_CEIL       3600U
#define CFG_VDDA_SPAN_MV_MIN       1U
#define CFG_VDDA_SPAN_MV_MAX       100U
#define CFG_VDDA_STABLE_MS_MIN     100U
#define CFG_VDDA_STABLE_MS_MAX     1000U
#define CFG_SUPPLY_POLL_MS_MIN     10U
#define CFG_SUPPLY_POLL_MS_MAX     100U
#define CFG_REFERENCE_TOLERANCE_MV_MIN 10U
#define CFG_REFERENCE_TOLERANCE_MV_MAX 200U
#define CFG_REFERENCE_SPAN_MV_MIN  1U
#define CFG_REFERENCE_SPAN_MV_MAX  50U
#define CFG_ANALOG_POLL_MS_MIN     100U
#define CFG_ANALOG_POLL_MS_MAX     1000U
#define CFG_TASK_TIMEOUT_MS_MIN    5000U
#define CFG_TASK_TIMEOUT_MS_MAX    60000U
#define CFG_CLIP_LOW_MIN           1U
#define CFG_CLIP_LOW_MAX           1024U
#define CFG_CLIP_HIGH_MIN          3071U
#define CFG_ADC_FULL_SCALE_CODE    4095U   /* 12 位 ADC 满量程码，clip_high 须小于它 */
#define CFG_WINDOW_POINTS_MIN      10000U
#define CFG_WINDOW_POINTS_MAX      20000U
#define CFG_MEAN_FLOOR_CODES_MIN   1U
#define CFG_MEAN_FLOOR_CODES_MAX   64U
#define CFG_NOISE_FLOOR_Q8_MIN     1U
#define CFG_NOISE_FLOOR_Q8_MAX     4096U
#define CFG_NOISE_SPREAD_PERCENT_MIN 1U
#define CFG_NOISE_SPREAD_PERCENT_MAX 100U

volatile startup_config_t s_startup_config;

void StartupConfig_Defaults(startup_config_t *config)
{
    /* 首轮台架命名工程配置（BOARD_ENG_PROFILE_GATE_SHADOW，源自研究分支实测放宽）：
     * reference_span 5→15 mV、mean_floor 4→8 码、noise_floor 1→8 码RMS、噪声变化 25→60%。
     * 这些是工程配置而非模拟规格，需单独登记与回归。 */
    *config = (startup_config_t){.vdda_min_mv = 3000U,
                                 .vdda_max_mv = 3600U,
                                 .vdda_span_mv = 10U,
                                 .vdda_stable_ms = 100U,
                                 .supply_poll_ms = 20U,
                                 .reference_tolerance_mv = 100U,
                                 .reference_span_mv = 15U,
                                 .reference_frames = 5U,
                                 .analog_poll_ms = 100U,
                                 .task_timeout_ms = 30000U,
                                 .clip_low = 32U,
                                 .clip_high = 4063U,
                                 .window_points = 10000U,
                                 .mean_floor_codes = 8U,
                                 .noise_floor_q8 = 2048U,
                                 .noise_spread_percent = 60U};
}

bool StartupConfig_Validate(const startup_config_t *c)
{
    return (c != NULL) && (c->vdda_min_mv >= CFG_VDDA_MIN_MV_FLOOR) &&
           (c->vdda_max_mv <= CFG_VDDA_MAX_MV_CEIL) && (c->vdda_min_mv < c->vdda_max_mv) &&
           (c->vdda_span_mv >= CFG_VDDA_SPAN_MV_MIN) && (c->vdda_span_mv <= CFG_VDDA_SPAN_MV_MAX) &&
           (c->vdda_stable_ms >= CFG_VDDA_STABLE_MS_MIN) &&
           (c->vdda_stable_ms <= CFG_VDDA_STABLE_MS_MAX) &&
           (c->supply_poll_ms >= CFG_SUPPLY_POLL_MS_MIN) &&
           (c->supply_poll_ms <= CFG_SUPPLY_POLL_MS_MAX) &&
           (c->reference_tolerance_mv >= CFG_REFERENCE_TOLERANCE_MV_MIN) &&
           (c->reference_tolerance_mv <= CFG_REFERENCE_TOLERANCE_MV_MAX) &&
           (c->reference_span_mv >= CFG_REFERENCE_SPAN_MV_MIN) &&
           (c->reference_span_mv <= CFG_REFERENCE_SPAN_MV_MAX) &&
           (c->reference_frames >= STARTUP_REFERENCE_FRAMES_MIN) &&
           (c->reference_frames <= STARTUP_REFERENCE_FRAMES_MAX) &&
           (c->analog_poll_ms >= CFG_ANALOG_POLL_MS_MIN) &&
           (c->analog_poll_ms <= CFG_ANALOG_POLL_MS_MAX) &&
           (c->task_timeout_ms >= CFG_TASK_TIMEOUT_MS_MIN) &&
           (c->task_timeout_ms <= CFG_TASK_TIMEOUT_MS_MAX) &&
           (c->clip_low >= CFG_CLIP_LOW_MIN) && (c->clip_low <= CFG_CLIP_LOW_MAX) &&
           (c->clip_high >= CFG_CLIP_HIGH_MIN) && (c->clip_high < CFG_ADC_FULL_SCALE_CODE) &&
           (c->window_points >= CFG_WINDOW_POINTS_MIN) &&
           (c->window_points <= CFG_WINDOW_POINTS_MAX) &&
           (c->mean_floor_codes >= CFG_MEAN_FLOOR_CODES_MIN) &&
           (c->mean_floor_codes <= CFG_MEAN_FLOOR_CODES_MAX) &&
           (c->noise_floor_q8 >= CFG_NOISE_FLOOR_Q8_MIN) &&
           (c->noise_floor_q8 <= CFG_NOISE_FLOOR_Q8_MAX) &&
           (c->noise_spread_percent >= CFG_NOISE_SPREAD_PERCENT_MIN) &&
           (c->noise_spread_percent <= CFG_NOISE_SPREAD_PERCENT_MAX);
}
