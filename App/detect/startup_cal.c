#include "startup_cal.h"
#include <stddef.h>

#define CAL_WINDOWS 10U
typedef struct {
    uint64_t sum_sq;
    uint32_t count, sum, minimum, maximum, mean_q16, rms_q8;
} cal_window_t;

typedef struct {
    startup_config_t config;
    startup_cal_context_t context;
    cal_window_t window[CAL_WINDOWS];
    cal_window_t accumulating;
    startup_cal_result_t candidate, result;
    uint64_t expected_first;
    uint32_t started_ms, next_window, window_count;
    bool have_sequence, have_result;
} startup_cal_private_t;
static startup_cal_private_t s_cal_private;
volatile startup_cal_metrics_t s_cal;

_Static_assert(sizeof(startup_cal_private_t) <= 1024U, "dark calibration state must remain bounded");

static uint32_t Cal_Isqrt64(uint64_t value)
{
    uint64_t result = 0U, bit = UINT64_C(1) << 62;
    while (bit > value)
        bit >>= 2;
    while (bit != 0U) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1) + bit;
        } else
            result >>= 1;
        bit >>= 2;
    }
    return (uint32_t)result;
}

static uint64_t Cal_Variance(const cal_window_t *w)
{
    uint64_t denominator = (uint64_t)w->count * w->count;
    uint64_t numerator = (uint64_t)w->count * w->sum_sq - (uint64_t)w->sum * w->sum;
    /* 商余数分开缩放；不能把最大约1.7e17的分子直接左移16位。 */
    return ((numerator / denominator) << 16) + ((numerator % denominator) << 16) / denominator;
}

static void Cal_ClearWindows(startup_cal_reason_t reason)
{
    s_cal_private.accumulating = (cal_window_t){.minimum = 4095U};
    s_cal_private.next_window = s_cal_private.window_count = 0U;
    s_cal_private.have_sequence = false;
    s_cal.windows = 0U;
    s_cal.reason = (uint32_t)reason;
    if (reason != STARTUP_CAL_REASON_NONE)
        ++s_cal.resets;
}

void StartupCal_Init(void)
{
    s_cal_private = (startup_cal_private_t){0};
    s_cal = (startup_cal_metrics_t){0};
}

bool StartupCal_Request(const startup_config_t *config, const startup_cal_context_t *context,
                        bool empty_confirmed, uint32_t now_ms)
{
    if (!empty_confirmed || (context == NULL) || !StartupConfig_Validate(config))
        return false;
    s_cal_private.config = *config;
    s_cal_private.context = *context;
    s_cal_private.started_ms = now_ms;
    s_cal.valid = 0U;
    ++s_cal.job_id;
    s_cal.accepted_points = s_cal.elapsed_ms = 0U;
    Cal_ClearWindows(STARTUP_CAL_REASON_NONE);
    s_cal.status = STARTUP_CAL_COLLECTING;
    return true;
}

static void Cal_CheckWindows(void)
{
    uint32_t i, j, mean_low = UINT32_MAX, mean_high = 0U;
    uint32_t rms_low = UINT32_MAX, rms_high = 0U, count_low = UINT32_MAX;
    uint32_t sorted[CAL_WINDOWS], mean_guard, noise_guard;
    cal_window_t total = {.minimum = 4095U};
    for (i = 0U; i < CAL_WINDOWS; ++i) {
        const cal_window_t *w = &s_cal_private.window[i];
        if (w->mean_q16 < mean_low)
            mean_low = w->mean_q16;
        if (w->mean_q16 > mean_high)
            mean_high = w->mean_q16;
        if (w->rms_q8 < rms_low)
            rms_low = w->rms_q8;
        if (w->rms_q8 > rms_high)
            rms_high = w->rms_q8;
        if (w->count < count_low)
            count_low = w->count;
        sorted[i] = w->rms_q8;
        total.count += w->count;
        total.sum += w->sum;
        total.sum_sq += w->sum_sq;
        if (w->minimum < total.minimum)
            total.minimum = w->minimum;
        if (w->maximum > total.maximum)
            total.maximum = w->maximum;
    }
    for (i = 1U; i < CAL_WINDOWS; ++i) {
        uint32_t value = sorted[i];
        for (j = i; (j != 0U) && (sorted[j - 1U] > value); --j)
            sorted[j] = sorted[j - 1U];
        sorted[j] = value;
    }
    {
        uint32_t denominator = 256U * Cal_Isqrt64(count_low);
        mean_guard = (6U * rms_high + denominator - 1U) / denominator;
    }
    if (mean_guard < s_cal_private.config.mean_floor_codes)
        mean_guard = s_cal_private.config.mean_floor_codes;
    noise_guard = ((sorted[4] + sorted[5]) / 2U) * s_cal_private.config.noise_spread_percent / 100U;
    if (noise_guard < s_cal_private.config.noise_floor_q8)
        noise_guard = s_cal_private.config.noise_floor_q8;
    if ((mean_high - mean_low) > (mean_guard << 16)) {
        s_cal.reason = STARTUP_CAL_REASON_DRIFT;
        return;
    }
    if ((rms_high - rms_low) > noise_guard) {
        s_cal.reason = STARTUP_CAL_REASON_NOISE_CHANGE;
        return;
    }
    s_cal_private.candidate =
        (startup_cal_result_t){.variance_q16 = Cal_Variance(&total),
                               .first = s_cal_private.expected_first - total.count,
                               .job_id = s_cal.job_id,
                               .generation = s_cal.generation + 1U,
                               .baseline_q16 = (uint32_t)(((uint64_t)total.sum << 16) / total.count),
                               .minimum = total.minimum,
                               .maximum = total.maximum,
                               .count = total.count,
                               .context = s_cal_private.context};
    s_cal_private.candidate.rms_q8 = Cal_Isqrt64(s_cal_private.candidate.variance_q16);
    s_cal.status = STARTUP_CAL_CANDIDATE;
}

void StartupCal_AddStats(const driver_sample_stats_t *s)
{
    cal_window_t *w = &s_cal_private.accumulating;
    if ((s_cal.status != STARTUP_CAL_COLLECTING) || (s == NULL))
        return;
    if ((s->count == 0U) || (s->count > 64U) || (s->minimum > s->maximum) || (s->maximum > 4095U) ||
        (s->sum > s->count * 4095U) || (s->sum_sq > (uint64_t)s->count * 4095U * 4095U) ||
        ((uint64_t)s->count * s->sum_sq < (uint64_t)s->sum * s->sum)) {
        Cal_ClearWindows(STARTUP_CAL_REASON_INVALID);
        return;
    }
    if (s->segment != s_cal_private.context.segment) {
        StartupCal_Cancel(STARTUP_CAL_REASON_CONDITION);
        return;
    }
    if (s_cal_private.have_sequence && (s->first != s_cal_private.expected_first))
        Cal_ClearWindows(STARTUP_CAL_REASON_GAP);
    if ((s->minimum < s_cal_private.config.clip_low) || (s->maximum > s_cal_private.config.clip_high)) {
        Cal_ClearWindows(STARTUP_CAL_REASON_CLIPPING);
        return;
    }
    s_cal_private.have_sequence = true;
    s_cal_private.expected_first = s->first + s->count;
    w->count += s->count;
    w->sum += s->sum;
    w->sum_sq += s->sum_sq;
    if (s->minimum < w->minimum)
        w->minimum = s->minimum;
    if (s->maximum > w->maximum)
        w->maximum = s->maximum;
    s_cal.accepted_points += s->count;
    if (w->count >= s_cal_private.config.window_points) {
        w->mean_q16 = (uint32_t)(((uint64_t)w->sum << 16) / w->count);
        w->rms_q8 = Cal_Isqrt64(Cal_Variance(w));
        s_cal_private.window[s_cal_private.next_window] = *w;
        s_cal_private.next_window = (s_cal_private.next_window + 1U) % CAL_WINDOWS;
        if (s_cal_private.window_count < CAL_WINDOWS)
            ++s_cal_private.window_count;
        s_cal.windows = s_cal_private.window_count;
        *w = (cal_window_t){.minimum = 4095U};
        if (s_cal_private.window_count == CAL_WINDOWS)
            Cal_CheckWindows();
    }
}

static bool Cal_SameContext(const startup_cal_context_t *a, const startup_cal_context_t *b)
{
    return (b != NULL) && (a->segment == b->segment) && (a->config_generation == b->config_generation) &&
           (a->power_generation == b->power_generation) && (a->adc_generation == b->adc_generation) &&
           (a->sample_hz == b->sample_hz) && (a->resolution_bits == b->resolution_bits) &&
           (a->oversampling_ratio == b->oversampling_ratio) &&
           (a->oversampling_shift == b->oversampling_shift) && (a->sample_cycles_x10 == b->sample_cycles_x10) &&
           (a->channel == b->channel) && (a->differential == b->differential) &&
           (a->zero_code == b->zero_code);
}

void StartupCal_Service(uint32_t now_ms, const startup_cal_context_t *current, bool conditions_ok)
{
    if ((s_cal.status != STARTUP_CAL_COLLECTING) && (s_cal.status != STARTUP_CAL_CANDIDATE) &&
        (s_cal.status != STARTUP_CAL_VALID))
        return;
    if (!conditions_ok || !Cal_SameContext(&s_cal_private.context, current)) {
        StartupCal_Cancel(STARTUP_CAL_REASON_CONDITION);
        return;
    }
    if (s_cal.status == STARTUP_CAL_VALID)
        return;
    s_cal.elapsed_ms = now_ms - s_cal_private.started_ms;
    if (s_cal.elapsed_ms >= s_cal_private.config.task_timeout_ms) {
        StartupCal_Fail(STARTUP_CAL_REASON_TIMEOUT);
        return;
    }
    if (s_cal.status == STARTUP_CAL_CANDIDATE) {
        s_cal_private.candidate.elapsed_ms = s_cal.elapsed_ms;
        s_cal_private.result = s_cal_private.candidate;
        s_cal_private.have_result = true;
        s_cal.generation = s_cal_private.result.generation;
        s_cal.baseline_q16 = s_cal_private.result.baseline_q16;
        s_cal.rms_q8 = s_cal_private.result.rms_q8;
        s_cal.minimum = s_cal_private.result.minimum;
        s_cal.maximum = s_cal_private.result.maximum;
        s_cal.reason = STARTUP_CAL_REASON_NONE;
        s_cal.status = STARTUP_CAL_VALID;
        s_cal.valid = 1U;
    }
}

void StartupCal_Cancel(startup_cal_reason_t reason)
{
    s_cal.valid = 0U;
    s_cal.reason = (uint32_t)reason;
    s_cal.status = STARTUP_CAL_CANCELLED;
}

void StartupCal_Fail(startup_cal_reason_t reason)
{
    s_cal.valid = 0U;
    s_cal.reason = (uint32_t)reason;
    s_cal.status = STARTUP_CAL_FAILED;
}

startup_cal_status_t StartupCal_GetStatus(void)
{
    return (startup_cal_status_t)s_cal.status;
}
bool StartupCal_GetResult(startup_cal_result_t *result)
{
    if ((result == NULL) || !s_cal_private.have_result)
        return false;
    *result = s_cal_private.result;
    return true;
}
