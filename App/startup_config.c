#include "startup_config.h"
#include <stddef.h>

volatile startup_config_t s_startup_config;

void StartupConfig_Defaults(startup_config_t *config)
{
    *config = (startup_config_t){.vdda_min_mv = 3000U,
                                 .vdda_max_mv = 3600U,
                                 .vdda_span_mv = 10U,
                                 .vdda_stable_ms = 100U,
                                 .supply_poll_ms = 20U,
                                 .reference_tolerance_mv = 100U,
                                 .reference_span_mv = 5U,
                                 .reference_frames = 5U,
                                 .analog_poll_ms = 100U,
                                 .task_timeout_ms = 30000U,
                                 .clip_low = 32U,
                                 .clip_high = 4063U,
                                 .window_points = 10000U,
                                 .mean_floor_codes = 4U,
                                 .noise_floor_q8 = 256U,
                                 .noise_spread_percent = 25U};
}

bool StartupConfig_Validate(const startup_config_t *c)
{
    return (c != NULL) && (c->vdda_min_mv >= 2500U) && (c->vdda_max_mv <= 3600U) &&
           (c->vdda_min_mv < c->vdda_max_mv) && (c->vdda_span_mv >= 1U) && (c->vdda_span_mv <= 100U) &&
           (c->vdda_stable_ms >= 100U) && (c->vdda_stable_ms <= 1000U) && (c->supply_poll_ms >= 10U) &&
           (c->supply_poll_ms <= 100U) && (c->reference_tolerance_mv >= 10U) &&
           (c->reference_tolerance_mv <= 200U) && (c->reference_span_mv >= 1U) &&
           (c->reference_span_mv <= 50U) && (c->reference_frames >= 5U) && (c->reference_frames <= 10U) &&
           (c->analog_poll_ms >= 100U) && (c->analog_poll_ms <= 1000U) && (c->task_timeout_ms >= 5000U) &&
           (c->task_timeout_ms <= 60000U) && (c->clip_low >= 1U) && (c->clip_low <= 1024U) &&
           (c->clip_high >= 3071U) && (c->clip_high < 4095U) && (c->window_points >= 10000U) &&
           (c->window_points <= 20000U) && (c->mean_floor_codes >= 1U) && (c->mean_floor_codes <= 64U) &&
           (c->noise_floor_q8 >= 1U) && (c->noise_floor_q8 <= 4096U) && (c->noise_spread_percent >= 1U) &&
           (c->noise_spread_percent <= 100U);
}
