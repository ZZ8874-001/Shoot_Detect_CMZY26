#ifndef APP_STARTUP_CONFIG_H
#define APP_STARTUP_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

/* 台架旁路：仍取得一帧有效诊断，但跳过模拟验收、稳定窗和暗场标定，转RAW。
 * 不旁路实测VDDA、配置、ADC硬件等待、采样时钟或DMA连续性检查。 */
#ifndef APP_ANALOG_CHECK_BYPASS
#define APP_ANALOG_CHECK_BYPASS 1
#endif
#if (APP_ANALOG_CHECK_BYPASS != 0) && (APP_ANALOG_CHECK_BYPASS != 1)
#error "APP_ANALOG_CHECK_BYPASS must be 0 or 1"
#endif

/* v1工程初值，不代表已实测的模拟精度；调试器修改后由命令13取快照应用。 */
typedef struct {
    uint32_t vdda_min_mv;
    uint32_t vdda_max_mv;
    uint32_t vdda_span_mv;
    uint32_t vdda_stable_ms;
    uint32_t supply_poll_ms;
    uint32_t reference_tolerance_mv;
    uint32_t reference_span_mv;
    uint32_t reference_frames;
    uint32_t analog_poll_ms;
    uint32_t task_timeout_ms;
    uint32_t clip_low;
    uint32_t clip_high;
    uint32_t window_points;
    uint32_t mean_floor_codes;
    uint32_t noise_floor_q8;
    uint32_t noise_spread_percent;
} startup_config_t;

extern volatile startup_config_t s_startup_config;
void StartupConfig_Defaults(startup_config_t *config);
bool StartupConfig_Validate(const startup_config_t *config);

#endif
