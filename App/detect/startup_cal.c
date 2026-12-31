#include "startup_cal.h"
#include <stddef.h>

#define CAL_WINDOWS 10U            /* 标定要求最近 10 个连续稳定窗口 */
#define CAL_Q16_SHIFT 16U          /* 均值/方差 Q16 定点 */
#define CAL_Q8_SCALE 256U          /* Q8 缩放 = 1 << 8 */
#define CAL_MEAN_GUARD_FACTOR 6U   /* 均值门 = ceil(6×最大窗口RMS/sqrt(最小窗口点数)) */
#define CAL_PERCENT_BASE 100U
#define CAL_MAX_SLICE_POINTS 64U   /* 单次摘要最多 64 点（AdcStream 切片上限） */
#define CAL_FULL_SCALE_CODE 4095U  /* 12 位 ADC 满量程码 */
#define CAL_STATE_MAX_BYTES 1024U  /* 标定私有状态有界上限 */
typedef struct {
    uint64_t sum_sq;
    uint32_t count, sum, minimum, maximum, mean_q16, rms_q8;
} cal_window_t;

typedef struct {
    startup_config_t config;
    startup_cal_context_t context;
    cal_window_t window[CAL_WINDOWS];
    cal_window_t accumulating;
    startup_cal_result_t candidate, result[STARTUP_CAL_PHASE_COUNT];
    uint64_t expected_first;
    uint32_t started_ms, next_window, window_count;
    uint32_t last_result_phase;
    bool have_sequence, have_result[STARTUP_CAL_PHASE_COUNT];
} startup_cal_private_t;
static startup_cal_private_t s_cal_private;
volatile startup_cal_metrics_t s_cal;

_Static_assert(sizeof(startup_cal_private_t) <= CAL_STATE_MAX_BYTES,
               "dark calibration state must remain bounded");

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
    return ((numerator / denominator) << CAL_Q16_SHIFT) +
           ((numerator % denominator) << CAL_Q16_SHIFT) / denominator;
}

static void Cal_ClearWindows(startup_cal_reason_t reason)
{
    s_cal_private.accumulating = (cal_window_t){.minimum = CAL_FULL_SCALE_CODE};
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
    if (!empty_confirmed || (context == NULL) || (context->phase >= STARTUP_CAL_PHASE_COUNT) ||
        !StartupConfig_Validate(config))
        return false;
    s_cal_private.config = *config;
    s_cal_private.context = *context;
    s_cal_private.started_ms = now_ms;
    s_cal.valid = 0U;
    s_cal.phase = context->phase;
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
    cal_window_t total = {.minimum = CAL_FULL_SCALE_CODE};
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
        uint32_t denominator = CAL_Q8_SCALE * Cal_Isqrt64(count_low);
        mean_guard = (CAL_MEAN_GUARD_FACTOR * rms_high + denominator - 1U) / denominator;
    }
    if (mean_guard < s_cal_private.config.mean_floor_codes)
        mean_guard = s_cal_private.config.mean_floor_codes;
    noise_guard = ((sorted[CAL_WINDOWS / 2U - 1U] + sorted[CAL_WINDOWS / 2U]) / 2U) *
                  s_cal_private.config.noise_spread_percent / CAL_PERCENT_BASE;
    if (noise_guard < s_cal_private.config.noise_floor_q8)
        noise_guard = s_cal_private.config.noise_floor_q8;
    if ((mean_high - mean_low) > (mean_guard << CAL_Q16_SHIFT)) {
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
                               .baseline_q16 = (uint32_t)(((uint64_t)total.sum << CAL_Q16_SHIFT) / total.count),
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
    if ((s->count == 0U) || (s->count > CAL_MAX_SLICE_POINTS) || (s->minimum > s->maximum) ||
        (s->maximum > CAL_FULL_SCALE_CODE) ||
        (s->sum > s->count * CAL_FULL_SCALE_CODE) || (s->sum_sq > (uint64_t)s->count * CAL_FULL_SCALE_CODE * CAL_FULL_SCALE_CODE) ||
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
        w->mean_q16 = (uint32_t)(((uint64_t)w->sum << CAL_Q16_SHIFT) / w->count);
        w->rms_q8 = Cal_Isqrt64(Cal_Variance(w));
        s_cal_private.window[s_cal_private.next_window] = *w;
        s_cal_private.next_window = (s_cal_private.next_window + 1U) % CAL_WINDOWS;
        if (s_cal_private.window_count < CAL_WINDOWS)
            ++s_cal_private.window_count;
        s_cal.windows = s_cal_private.window_count;
        *w = (cal_window_t){.minimum = CAL_FULL_SCALE_CODE};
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
           (a->zero_code == b->zero_code) && (a->phase == b->phase) &&
           (a->emitter_enabled == b->emitter_enabled) &&
           (a->emitter_period_us == b->emitter_period_us) && (a->emitter_high_us == b->emitter_high_us);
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
        uint32_t phase = s_cal_private.context.phase;
        s_cal_private.result[phase] = s_cal_private.candidate;
        s_cal_private.have_result[phase] = true;
        s_cal_private.last_result_phase = phase;
        s_cal.generation = s_cal_private.result[phase].generation;
        s_cal.baseline_q16 = s_cal_private.result[phase].baseline_q16;
        s_cal.rms_q8 = s_cal_private.result[phase].rms_q8;
        s_cal.minimum = s_cal_private.result[phase].minimum;
        s_cal.maximum = s_cal_private.result[phase].maximum;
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
    return StartupCal_GetResultForPhase((startup_cal_phase_t)s_cal_private.last_result_phase, result);
}
bool StartupCal_GetResultForPhase(startup_cal_phase_t phase, startup_cal_result_t *result)
{
    if ((result == NULL) || ((uint32_t)phase >= STARTUP_CAL_PHASE_COUNT) || !s_cal_private.have_result[phase])
        return false;
    *result = s_cal_private.result[phase];
    return true;
}
