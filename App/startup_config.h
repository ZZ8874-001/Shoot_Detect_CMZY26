#ifndef APP_STARTUP_CONFIG_H
#define APP_STARTUP_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

/* 临时台架旁路已移除，不能让旧构建选项静默生成不同语义的镜像。 */
#ifdef APP_ANALOG_CHECK_BYPASS
#error "APP_ANALOG_CHECK_BYPASS was removed; use the full startup sequence"
#endif

/* reference_frames 的校验范围；数组大小按上限定义（main_app 私有参考序列）。 */
#define STARTUP_REFERENCE_FRAMES_MIN 5U
#define STARTUP_REFERENCE_FRAMES_MAX 10U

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
