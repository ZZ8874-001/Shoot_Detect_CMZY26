#include "highpass_cal.h"
#include <math.h>
#include <stddef.h>
#include <string.h>

#define HP_BINS 320U
#define HP_MIN_BIN_POINTS 64U
#define HP_BIN_GROWTH 20U       /* 后续桶约为当前经过时间的1/20；不缓存整段波形。 */
#define HP_GRID 41U
#define HP_REFINE_PAIRS 10U
#define HP_WORK_POINTS 4U
#define HP_MAX_SLICE 64U
#define HP_EDGE_MAX_US 100U
#define HP_FIT_BUDGET_MS 5000U
#define HP_Q31 2147483648.0f
#define HP_LN2 0.69314718056f
#define HP_TWO_PI 6.28318530718f

typedef struct { uint32_t first, count; float mean; } hp_bin_t;
typedef struct {
    hpcal_config_t config;
    startup_cal_context_t context;
    hpcal_result_t work;
    hp_bin_t bin[HP_BINS];
    uint64_t begin, expected, sum, square;
    uint32_t bin_first, bin_points, bin_target, end_points, started_ms, fit_ms;
    uint32_t tail_points;
    float tail_sum, tail_low, tail_high, tail_noise, anchor, pre_noise;
    /* τ外层搜索，A/B为给定τ下的加权线性最小二乘；残差第二遍直接算，避免消差。 */
    uint32_t grid, refine, side, pass, cursor;
    float log_low, log_high, log_step, test_log, test_tau, sample_decay, sample_norm;
    float sw, sx, sy, sxx, sxy, syy, amplitude, offset, error;
    float best_log, best_error, best_a, best_b, best_r2;
    float left_error;
    bool sequence, have_best, have_result[HPCAL_DIRECTIONS];
} hpcal_private_t;
static hpcal_private_t s_hpcal_private;
volatile hpcal_metrics_t s_hpcal;
volatile hpcal_config_t s_hpcal_config;
_Static_assert(sizeof(hpcal_private_t) <= 5120U, "highpass calibration state must remain bounded");

void HpCal_Defaults(hpcal_config_t *c)
{
    *c = (hpcal_config_t){.observation_ms = 30000U, .blank_us = 1000U,
        .tau_min_us = 10000U, .tau_max_us = 5000000U, .min_amplitude_codes = 16U,
        .min_snr = 12U, .residual_percent = 3U, .tau_spread_percent = 0U};
}
bool HpCal_ValidateConfig(const hpcal_config_t *c)
{
    return c != NULL && c->observation_ms >= 5000U && c->observation_ms <= 60000U &&
        c->blank_us >= 100U && c->blank_us <= 10000U &&
        c->tau_min_us >= 10000U && c->tau_min_us < c->tau_max_us &&
        c->tau_max_us <= c->observation_ms * 1000U / 6U &&
        c->blank_us <= c->tau_min_us / 2U &&
        c->min_amplitude_codes >= 8U && c->min_amplitude_codes <= 1024U &&
        c->min_snr >= 6U && c->min_snr <= 100U &&
        c->residual_percent >= 1U && c->residual_percent <= 10U &&
        (c->tau_spread_percent == 0U ||
         (c->tau_spread_percent >= 10U && c->tau_spread_percent <= 40U));
}
void HpCal_Init(void)
{
    hpcal_config_t defaults;
    memset(&s_hpcal_private, 0, sizeof(s_hpcal_private));
    s_hpcal = (hpcal_metrics_t){0};
    HpCal_Defaults(&defaults);
    s_hpcal_config = defaults;
}
static bool Hp_SameContext(const startup_cal_context_t *a, const startup_cal_context_t *b)
{
    return b != NULL && a->source == b->source && a->segment == b->segment &&
        a->config_generation == b->config_generation && a->power_generation == b->power_generation &&
        a->adc_generation == b->adc_generation && a->sample_hz == b->sample_hz &&
        a->resolution_bits == b->resolution_bits && a->oversampling_ratio == b->oversampling_ratio &&
        a->oversampling_shift == b->oversampling_shift && a->sample_cycles_x10 == b->sample_cycles_x10 &&
        a->channel == b->channel && a->differential == b->differential && a->zero_code == b->zero_code &&
        a->vdda_mv == b->vdda_mv && a->reference_mv == b->reference_mv;
}
bool HpCal_Begin(const hpcal_config_t *c, const startup_cal_context_t *context)
{
    if (!HpCal_ValidateConfig(c) || context == NULL || context->resolution_bits != 12U ||
        context->sample_hz < 1000U || context->sample_hz > 200000U ||
        context->vdda_mv < 3000U || context->vdda_mv > 3600U)
        return false;
    s_hpcal_private.config = *c;
    s_hpcal_private.context = *context;
    if (++s_hpcal.job_id == 0U) ++s_hpcal.job_id;
    s_hpcal.status = HPCAL_IDLE;
    s_hpcal.reason = s_hpcal.valid = s_hpcal.fitted_mask = 0U;
    s_hpcal.loaded_from_flash = 0U;
    return true;
}
static void Hp_Save(void)
{
    hpcal_result_t *w = &s_hpcal_private.work;
    w->reason = s_hpcal.reason;
    w->bins = s_hpcal.bins;
    w->samples = s_hpcal.samples;
    if (s_hpcal.direction == HPCAL_LIGHT_ON)
        s_hpcal.forward = *w;
    else
        s_hpcal.reverse = *w;
    s_hpcal_private.have_result[s_hpcal.direction] = true;
}
void HpCal_Fail(hpcal_reason_t reason)
{
    s_hpcal.valid = 0U;
    s_hpcal.status = HPCAL_FAILED;
    s_hpcal.reason = (uint32_t)reason;
    if (s_hpcal_private.work.job_id == s_hpcal.job_id && s_hpcal.job_id != 0U) {
        s_hpcal.fitted_mask &= ~(1UL << s_hpcal.direction);
        Hp_Save();
    }
}
void HpCal_Cancel(hpcal_reason_t reason)
{
    s_hpcal.valid = 0U;
    if(s_hpcal.job_id==0U)return;
    if (s_hpcal.status == HPCAL_COLLECTING || s_hpcal.status == HPCAL_FITTING ||
        s_hpcal.status == HPCAL_COMPLETE || s_hpcal.status == HPCAL_IDLE) {
        s_hpcal.status = HPCAL_CANCELLED;
        s_hpcal.reason = (uint32_t)reason;
    }
}
static bool Hp_SetDirection(hpcal_direction_t direction, const startup_cal_result_t *pre, uint32_t now)
{
    hpcal_private_t *p = &s_hpcal_private;
    uint32_t expected_phase = direction == HPCAL_LIGHT_ON ? STARTUP_CAL_DARK : STARTUP_CAL_LIGHT;
    if ((uint32_t)direction >= HPCAL_DIRECTIONS || pre == NULL || s_hpcal.job_id == 0U ||
        s_hpcal.status == HPCAL_COLLECTING || s_hpcal.status == HPCAL_FITTING)
        return false;
    s_hpcal.direction = (uint32_t)direction;
    s_hpcal.fitted_mask &= ~(1UL << (uint32_t)direction);
    s_hpcal.status = HPCAL_COLLECTING;
    s_hpcal.reason = s_hpcal.valid = s_hpcal.samples = s_hpcal.bins = s_hpcal.fit_evaluations = 0U;
    s_hpcal.elapsed_ms = 0U;
    p->work = (hpcal_result_t){.job_id = s_hpcal.job_id, .direction = (uint32_t)direction,
        .context = p->context,
        .precondition_generation = pre->generation, .minimum = 4095U, .config = p->config};
    p->work.context.phase = direction == HPCAL_LIGHT_ON ? STARTUP_CAL_LIGHT : STARTUP_CAL_DARK;
    p->work.context.emitter_enabled = direction == HPCAL_LIGHT_ON ? 1U : 0U;
    if (direction == HPCAL_LIGHT_OFF)
        p->work.context.emitter_period_us = p->work.context.emitter_high_us = 0U;
    p->started_ms = now;
    p->sequence = false;
    if (!Hp_SameContext(&p->context, &pre->context) || pre->context.phase != expected_phase ||
        pre->count < 100000U || pre->context.emitter_enabled != (direction == HPCAL_LIGHT_OFF ? 1U : 0U) ||
        (direction == HPCAL_LIGHT_OFF && (pre->context.emitter_period_us == 0U ||
                                         pre->context.emitter_high_us != pre->context.emitter_period_us))) {
        HpCal_Fail(HPCAL_REASON_BASELINE);
        return false;
    }
    p->pre_noise = (float)pre->rms_q8 / 256.0f;
    return true;
}
bool HpCal_StartDirection(hpcal_direction_t direction, uint64_t before, uint64_t after,
                         const startup_cal_result_t *pre, uint32_t now)
{
    hpcal_private_t *p = &s_hpcal_private;
    if (!Hp_SetDirection(direction, pre, now)) return false;
    p->work.edge_before = before;
    p->work.edge_after = after;
    p->started_ms = now;
    s_hpcal.status = HPCAL_COLLECTING;
    s_hpcal.elapsed_ms = 0U;
    if (after < before || after - before > (uint64_t)p->context.sample_hz * HP_EDGE_MAX_US / 1000000U ||
        after > UINT64_MAX - (uint64_t)(p->config.observation_ms + 1000U) * p->context.sample_hz / 1000U) {
        HpCal_Fail(HPCAL_REASON_EDGE);
        return false;
    }
    p->work.edge_width_samples = (uint32_t)(after - before);
    /* first=i 对应第 i+1 个触发；排除跨边沿组、额外一组保护及可配置消隐。 */
    p->begin = after + 1U + ((uint64_t)p->config.blank_us * p->context.sample_hz + 999999U) / 1000000U;
    p->end_points = (uint32_t)((uint64_t)p->config.observation_ms * p->context.sample_hz / 1000U);
    p->sum = p->square = 0U;
    p->bin_points = 0U;
    p->bin_target = HP_MIN_BIN_POINTS;
    p->tail_points = 0U;
    p->tail_sum = p->tail_high = p->tail_noise = 0.0f;
    p->tail_low = 4095.0f;
    return true;
}
static bool Hp_FlushBin(void)
{
    hpcal_private_t *p = &s_hpcal_private;
    uint32_t n = p->bin_points;
    if (n == 0U)
        return true;
    if (s_hpcal.bins >= HP_BINS) {
        HpCal_Fail(HPCAL_REASON_RANGE);
        return false;
    }
    hp_bin_t *b = &p->bin[s_hpcal.bins++];
    *b = (hp_bin_t){p->bin_first, n, (float)p->sum / (float)n};
    if (p->bin_first >= p->end_points * 4U / 5U) {
        /* 单桶最多约60万点，12位码的 n*sumsq 与 sum^2 仍在 uint64_t 内。 */
        uint64_t numerator = p->square * n - p->sum * p->sum;
        float noise = sqrtf((float)numerator / ((float)n * (float)n));
        p->tail_sum += b->mean * (float)n;
        p->tail_points += n;
        if (b->mean < p->tail_low) p->tail_low = b->mean;
        if (b->mean > p->tail_high) p->tail_high = b->mean;
        if (noise > p->tail_noise) p->tail_noise = noise;
    }
    p->bin_points = 0U;
    p->sum = p->square = 0U;
    p->bin_target = (b->first + n) / HP_BIN_GROWTH;
    if (p->bin_target < HP_MIN_BIN_POINTS) p->bin_target = HP_MIN_BIN_POINTS;
    return true;
}
static void Hp_StartEvaluation(float log_tau)
{
    hpcal_private_t *p = &s_hpcal_private;
    p->test_log = log_tau;
    p->test_tau = expf(log_tau);
    p->sample_decay = 1.0f / ((float)p->context.sample_hz * p->test_tau);
    p->sample_norm = 1.0f / -expm1f(-p->sample_decay);
    p->cursor = p->pass = 0U;
    p->sw = p->sx = p->sy = p->sxx = p->sxy = p->syy = p->error = 0.0f;
}
static void Hp_StartFit(uint32_t now)
{
    hpcal_private_t *p = &s_hpcal_private;
    if (!Hp_FlushBin()) return;
    if (s_hpcal.bins < 20U || p->tail_points == 0U) {
        HpCal_Fail(HPCAL_REASON_RANGE);
        return;
    }
    /* 仅平移数值原点，B仍自由拟合；大静态偏移不能淹没小响应的R²有效位。 */
    p->anchor = p->tail_sum / (float)p->tail_points;
    p->fit_ms = now;
    p->grid = p->refine = p->side = 0U;
    p->have_best = false;
    p->log_low = logf((float)p->config.tau_min_us / 1000000.0f);
    p->log_high = logf((float)p->config.tau_max_us / 1000000.0f);
    p->log_step = (p->log_high - p->log_low) / (float)(HP_GRID - 1U);
    s_hpcal.status = HPCAL_FITTING;
    Hp_StartEvaluation(p->log_low);
}
void HpCal_AddStats(const driver_sample_stats_t *s)
{
    hpcal_private_t *p = &s_hpcal_private;
    if (s_hpcal.status != HPCAL_COLLECTING || s == NULL) return;
    if (s->segment != p->context.segment || s->count == 0U || s->count > HP_MAX_SLICE ||
        s->first > UINT64_MAX - s->count || s->minimum > s->maximum || s->maximum > 4095U ||
        s->sum < s->minimum * s->count || s->sum > s->maximum * s->count ||
        s->sum_sq < (uint64_t)s->minimum * s->minimum * s->count ||
        s->sum_sq > (uint64_t)s->maximum * s->maximum * s->count ||
        s->sum_sq * s->count < (uint64_t)s->sum * s->sum) {
        HpCal_Fail(HPCAL_REASON_GAP);
        return;
    }
    if (p->sequence && s->first != p->expected) {
        HpCal_Fail(HPCAL_REASON_GAP);
        return;
    }
    if (!p->sequence && s->first > p->begin + HP_MAX_SLICE) {
        HpCal_Fail(HPCAL_REASON_GAP);
        return;
    }
    p->sequence = true;
    p->expected = s->first + s->count;
    if (p->expected <= p->work.edge_before) return;
    if (s->minimum < p->work.minimum) p->work.minimum = s->minimum;
    if (s->maximum > p->work.maximum) p->work.maximum = s->maximum;
    if (s->minimum < 32U || s->maximum > 4063U) {
        HpCal_Fail(HPCAL_REASON_CLIPPING);
        return;
    }
    if (s->first < p->begin) return; /* 不按摘要均值猜测跨边界的单点值 */
    uint64_t offset = s->first - p->begin;
    if (offset >= p->end_points) return;
    if (p->bin_points == 0U) p->bin_first = (uint32_t)offset;
    p->sum += s->sum;
    p->square += s->sum_sq;
    p->bin_points += s->count;
    s_hpcal.samples += s->count;
    if (p->bin_points >= p->bin_target) (void)Hp_FlushBin();
}
static float Hp_BinX(const hp_bin_t *b)
{
    hpcal_private_t *p = &s_hpcal_private;
    /* 对桶内离散采样的指数精确求平均；大桶不当作中点单样本。 */
    return expf(-(float)b->first * p->sample_decay) *
        -expm1f(-(float)b->count * p->sample_decay) * p->sample_norm / (float)b->count;
}
static uint32_t Hp_Unsigned(float value, float scale)
{
    return (uint32_t)(value * scale + 0.5f);
}
static bool Hp_MeasureDecay(float *early, float *late)
{
    hpcal_private_t *p = &s_hpcal_private;
    if (s_hpcal.bins < 2U) return false;
    float low = p->bin[0].mean, high = low;
    uint32_t low_index = 0U, high_index = 0U;
    /* 峰谷与交叉点使用本方向、本次消隐后的同一条桶均值曲线。
     * 原始单点极值只用于削顶监测，避免噪声尖点把交叉阈值推到曲线之外。 */
    for (uint32_t i = 1U; i < s_hpcal.bins; ++i) {
        float value = p->bin[i].mean;
        if (value < low) { low = value; low_index = i; }
        if (value > high) { high = value; high_index = i; }
    }
    float span = high - low;
    if (!isfinite(span) || span <= 0.0f) return false;
    bool positive = p->best_a > 0.0f;
    uint32_t peak = positive ? high_index : low_index;
    float endpoint = positive ? low : high;
    if (!positive) span = -span;
    const float fractions[3] = {0.8f, 0.4f, 0.2f};
    float times[3] = {0.0f}, previous = 1.0f;
    const hp_bin_t *first = &p->bin[peak];
    float previous_time = ((float)first->first + ((float)first->count - 1.0f) * 0.5f) /
                          (float)p->context.sample_hz;
    uint32_t found = 0U;
    /* 从实测峰值之后按80%→40%→20%的时间顺序查找，不把上升段或较早的噪声穿越串入。 */
    for (uint32_t i = peak + 1U; i < s_hpcal.bins && found < 3U; ++i) {
        const hp_bin_t *b = &p->bin[i];
        float level = (b->mean - endpoint) / span;
        float t = ((float)b->first + ((float)b->count - 1.0f) * 0.5f) / (float)p->context.sample_hz;
        while (found < 3U && previous >= fractions[found] && level < fractions[found]) {
            times[found] = previous_time + (t - previous_time) *
                           (previous - fractions[found]) / (previous - level);
            ++found;
        }
        previous = level; previous_time = t;
    }
    if (found != 3U || times[0] >= times[1] || times[1] >= times[2]) return false;
    *early = (times[1] - times[0]) / HP_LN2;
    *late = (times[2] - times[1]) / HP_LN2;
    return isfinite(*early) && isfinite(*late) && *early > 0.0f && *late > 0.0f;
}
static void Hp_FinishFit(void)
{
    hpcal_private_t *p = &s_hpcal_private;
    hpcal_result_t *w = &p->work;
    if (!p->have_best) { HpCal_Fail(HPCAL_REASON_NO_RESPONSE); return; }
    float tau = expf(p->best_log), amplitude = fabsf(p->best_a);
    float baseline = p->anchor + p->best_b;
    float noise = fmaxf(p->pre_noise, p->tail_noise);
    float residual = sqrtf(fmaxf(0.0f, p->best_error) / p->sw);
    w->tau_us = Hp_Unsigned(tau, 1000000.0f);
    w->amplitude_q16 = (int32_t)(p->best_a * 65536.0f);
    w->baseline_q16 = Hp_Unsigned(fmaxf(0.0f, fminf(4095.0f, baseline)), 65536.0f);
    w->fit_rms_q8 = Hp_Unsigned(residual, 256.0f);
    w->r2_ppm = Hp_Unsigned(fmaxf(0.0f, fminf(1.0f, p->best_r2)), 1000000.0f);
    w->noise_q8 = Hp_Unsigned(noise, 256.0f);
    if (amplitude < fmaxf((float)p->config.min_amplitude_codes, noise * (float)p->config.min_snr)) {
        HpCal_Fail(HPCAL_REASON_NO_RESPONSE); return;
    }
    if (w->tau_us <= p->config.tau_min_us * 105U / 100U ||
        w->tau_us >= p->config.tau_max_us * 95U / 100U) {
        HpCal_Fail(HPCAL_REASON_RANGE); return;
    }
    if (baseline < 32.0f || baseline > 4063.0f || p->best_r2 < (float)HPCAL_MIN_R2_PPM / 1000000.0f ||
        residual > fmaxf(0.5f, amplitude * (float)p->config.residual_percent / 100.0f)) {
        HpCal_Fail(HPCAL_REASON_MODEL); return;
    }
    float early, late;
    if (!Hp_MeasureDecay(&early, &late)) {
        HpCal_Fail(HPCAL_REASON_MODEL); return;
    }
    w->tau_early_us = Hp_Unsigned(fmaxf(0.0f, early), 1000000.0f);
    w->tau_late_us = Hp_Unsigned(fmaxf(0.0f, late), 1000000.0f);
    float tolerance = tau * (float)p->config.tau_spread_percent / 100.0f;
    /* 默认保留早/晚段等效τ供DSP判断；只有显式请求严格单极点检查时才按偏差拒绝。 */
    if (p->config.tau_spread_percent != 0U &&
        (fabsf(early - tau) > tolerance || fabsf(late - tau) > tolerance)) {
        HpCal_Fail(HPCAL_REASON_MODEL); return;
    }
    float plateau_tolerance = fmaxf(4.0f, amplitude * 0.01f);
    if ((float)p->config.observation_ms / 1000.0f < 6.0f * tau ||
        fabsf(p->tail_sum / (float)p->tail_points - baseline) > plateau_tolerance ||
        p->tail_high - p->tail_low > plateau_tolerance) {
        HpCal_Fail(HPCAL_REASON_NOT_SETTLED); return;
    }
    w->corner_millihz = Hp_Unsigned(1.0f / (HP_TWO_PI * tau), 1000.0f);
    w->one_minus_alpha_q31 = Hp_Unsigned(-expm1f(-1.0f / ((float)p->context.sample_hz * tau)), HP_Q31);
    w->alpha_q31 = UINT32_C(0x80000000) - w->one_minus_alpha_q31;
    s_hpcal.reason = HPCAL_REASON_NONE;
    s_hpcal.status = HPCAL_COMPLETE;
    s_hpcal.fitted_mask |= 1UL << s_hpcal.direction;
    Hp_Save();
}
static void Hp_NextEvaluation(void)
{
    hpcal_private_t *p = &s_hpcal_private;
    ++s_hpcal.fit_evaluations;
    if (isfinite(p->error) && isfinite(p->amplitude) && isfinite(p->offset) &&
        (!p->have_best || p->error < p->best_error)) {
        float total = p->syy - p->sy * p->sy / p->sw;
        p->have_best = true;
        p->best_error = p->error; p->best_log = p->test_log;
        p->best_a = p->amplitude; p->best_b = p->offset;
        p->best_r2 = total > 0.0f ? 1.0f - p->error / total : 0.0f;
    }
    if (++p->grid < HP_GRID) {
        Hp_StartEvaluation(logf((float)p->config.tau_min_us / 1000000.0f) + p->log_step * (float)p->grid);
        return;
    }
    if (p->grid == HP_GRID) {
        if (!p->have_best) { HpCal_Fail(HPCAL_REASON_NO_RESPONSE); return; }
        p->log_low = fmaxf(p->log_low, p->best_log - p->log_step);
        p->log_high = fminf(p->log_high, p->best_log + p->log_step);
        p->side = 0U;
    } else if (p->side == 0U) {
        p->left_error = p->error;
        p->side = 1U;
        Hp_StartEvaluation(p->log_high - (p->log_high - p->log_low) / 3.0f);
        return;
    } else {
        if (p->left_error < p->error) p->log_high -= (p->log_high - p->log_low) / 3.0f;
        else p->log_low += (p->log_high - p->log_low) / 3.0f;
        p->side = 0U;
        if (++p->refine == HP_REFINE_PAIRS) { Hp_FinishFit(); return; }
    }
    Hp_StartEvaluation(p->log_low + (p->log_high - p->log_low) / 3.0f);
}
void HpCal_Service(uint32_t now, const startup_cal_context_t *current, bool conditions)
{
    hpcal_private_t *p = &s_hpcal_private;
    if (s_hpcal.status != HPCAL_COLLECTING && s_hpcal.status != HPCAL_FITTING && !s_hpcal.valid) return;
    if (!conditions || !Hp_SameContext(&p->context, current)) {
        HpCal_Cancel(HPCAL_REASON_CONDITION); return;
    }
    if (s_hpcal.valid) return;
    s_hpcal.elapsed_ms = now - p->started_ms;
    if (s_hpcal.status == HPCAL_COLLECTING) {
        if (p->sequence && p->expected >= p->begin + p->end_points) Hp_StartFit(now);
        else if (s_hpcal.elapsed_ms >= p->config.observation_ms + 1000U) HpCal_Fail(HPCAL_REASON_TIMEOUT);
        return;
    }
    if (now - p->fit_ms >= HP_FIT_BUDGET_MS) { HpCal_Fail(HPCAL_REASON_TIMEOUT); return; }
    uint32_t end = p->cursor + HP_WORK_POINTS;
    if (end > s_hpcal.bins) end = s_hpcal.bins;
    for (; p->cursor < end; ++p->cursor) {
        const hp_bin_t *b = &p->bin[p->cursor];
        float x = Hp_BinX(b), y = b->mean - p->anchor;
        float weight = (float)b->count / (float)p->context.sample_hz;
        if (p->pass == 0U) {
            p->sw += weight; p->sx += weight * x; p->sy += weight * y;
            p->sxx += weight * x * x; p->sxy += weight * x * y; p->syy += weight * y * y;
        } else {
            float residual = y - p->offset - p->amplitude * x;
            p->error += weight * residual * residual;
        }
    }
    if (p->cursor != s_hpcal.bins) return;
    if (p->pass == 0U) {
        float denominator = p->sxx - p->sx * p->sx / p->sw;
        if (denominator <= 0.0f || !isfinite(denominator)) {
            HpCal_Fail(HPCAL_REASON_MODEL); return;
        }
        p->amplitude = (p->sxy - p->sx * p->sy / p->sw) / denominator;
        p->offset = (p->sy - p->amplitude * p->sx) / p->sw;
        p->pass = 1U; p->cursor = 0U;
    } else Hp_NextEvaluation();
}
bool HpCal_Commit(const startup_cal_context_t *current, bool conditions)
{
    if (!conditions || s_hpcal.status != HPCAL_COMPLETE ||
        !Hp_SameContext(&s_hpcal_private.context, current) ||
        current->phase != STARTUP_CAL_LIGHT || current->emitter_enabled != 1U ||
        current->emitter_period_us == 0U || current->emitter_period_us != current->emitter_high_us ||
        s_hpcal.fitted_mask != 3U ||
        s_hpcal.forward.job_id != s_hpcal.job_id || s_hpcal.reverse.job_id != s_hpcal.job_id) {
        s_hpcal.valid = 0U;
        if (s_hpcal.reason == HPCAL_REASON_NONE) {
            if (s_hpcal.reverse.job_id == s_hpcal.job_id && s_hpcal.reverse.reason != HPCAL_REASON_NONE)
                s_hpcal.reason = s_hpcal.reverse.reason;
            else if (s_hpcal.forward.job_id == s_hpcal.job_id && s_hpcal.forward.reason != HPCAL_REASON_NONE)
                s_hpcal.reason = s_hpcal.forward.reason;
            else
                s_hpcal.reason = HPCAL_REASON_CONDITION;
        }
        return false;
    }
    s_hpcal.valid = 1U;
    s_hpcal.reason = HPCAL_REASON_NONE;
    return true;
}
bool HpCal_GetResult(hpcal_direction_t direction, hpcal_result_t *result)
{
    if ((uint32_t)direction >= HPCAL_DIRECTIONS || result == NULL || !s_hpcal_private.have_result[direction])
        return false;
    *result = direction == HPCAL_LIGHT_ON ? s_hpcal.forward : s_hpcal.reverse;
    return true;
}
void HpCal_UseStored(const hpcal_result_t *forward,const hpcal_result_t *reverse,
                     const startup_cal_context_t *current)
{
    if(forward==NULL||reverse==NULL||current==NULL)return;
    s_hpcal.forward=*forward;s_hpcal.reverse=*reverse;
    s_hpcal.job_id=forward->job_id;s_hpcal.fitted_mask=3U;s_hpcal.valid=1U;
    s_hpcal.reason=HPCAL_REASON_NONE;s_hpcal.status=HPCAL_COMPLETE;s_hpcal.loaded_from_flash=1U;
    s_hpcal_private.context=*current;
    s_hpcal_private.have_result[0]=s_hpcal_private.have_result[1]=true;
}
