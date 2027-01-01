#include "waveform_recorder.h"
#include <stddef.h>

/* 单发弹丸波形录制核心：去直流、短窗RMS触发、独立录制环、冻结与分片CRC。
 * 全部为整数运算，不依赖HAL/CAN/应用状态；状态机与验收用例见
 * Docs/Waveform_Recording_Plan.md §4-§6。 */

#define WAVEFORM_Q16_BITS          16U
#define WAVEFORM_RESIDUAL_Q4_SHIFT 12U  /* Q16 残差 -> Q4，|r|<=65520 时平方可放入u32 */
#define WAVEFORM_RESIDUAL_Q4_MAX   65535
#define WAVEFORM_CRC32_POLY        0xEDB88320UL
#define WAVEFORM_CRC32_INIT        0xFFFFFFFFUL

/* 独立录制环：静态6500半字；本次逻辑环长为N，写入位置为 index % N。 */
volatile uint16_t g_waveform_ring[WAVEFORM_RING_CAPACITY];
/* RMS平方历史（最多16个u32），单独命名便于链接预算核对。 */
static uint32_t s_waveform_rms_history[WAVEFORM_RMS_HISTORY_MAX];

typedef struct {
    waveform_config_t config;
    uint32_t post_points, points;
    uint32_t state, reason;
    uint32_t armed_segment;
    uint32_t warm_count, warmed;
    uint64_t warm_sum, warm_sum_sq;
    uint32_t rms_index, rms_count;
    uint64_t rms_sum;
    uint32_t dc_q16, noise_rms_q8, threshold_q8;
    uint32_t candidate_active, candidate_count;
    uint64_t candidate_start;
    uint64_t trigger_k;
    uint32_t post_progress;
    uint32_t sample_count;
    uint32_t crc_state, crc_index, crc_final;
    uint32_t min_code, max_code;
    uint64_t window_first, first_tick;
    uint32_t oldest_offset;
    uint32_t base_set;
    uint64_t expected_next, tick_base;
} waveform_private_t;
static waveform_private_t s_waveform_private;

_Static_assert(sizeof(g_waveform_ring) == 13000U, "waveform ring must stay 13000 bytes");
_Static_assert(sizeof(s_waveform_rms_history) == 64U, "RMS history must stay 64 bytes");
_Static_assert(WAVEFORM_MAX_POINTS == 6500U, "max window must be 6500 points");

/* 正负对称的最近舍入，不依赖负数右移的实现行为。 */
static int64_t WaveformRecorder_RoundShift(int64_t value, uint32_t shift)
{
    int64_t half = INT64_C(1) << (shift - 1U);
    if (value >= 0)
        return (value + half) >> shift;
    return -(((-value) + half) >> shift);
}

static uint64_t WaveformRecorder_Isqrt64(uint64_t value)
{
    uint64_t result = 0U;
    uint64_t bit = UINT64_C(1) << 62U;
    while (bit > value)
        bit >>= 2U;
    while (bit != 0U) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1U) + bit;
        } else {
            result >>= 1U;
        }
        bit >>= 2U;
    }
    return result;
}

static uint32_t WaveformRecorder_CrcByte(uint32_t crc, uint8_t byte)
{
    uint32_t i;
    crc ^= (uint32_t)byte;
    for (i = 0U; i < 8U; ++i)
        crc = ((crc & 1U) != 0U) ? ((crc >> 1U) ^ WAVEFORM_CRC32_POLY) : (crc >> 1U);
    return crc;
}

void WaveformRecorder_Init(void)
{
    uint32_t i;
    s_waveform_private = (waveform_private_t){0};
    s_waveform_private.points = WAVEFORM_PRE_POINTS + WAVEFORM_POST_MS_MIN * WAVEFORM_POST_POINTS_PER_MS;
    s_waveform_private.crc_state = WAVEFORM_CRC32_INIT;
    for (i = 0U; i < WAVEFORM_RMS_HISTORY_MAX; ++i)
        s_waveform_rms_history[i] = 0U;
}

bool WaveformRecorder_ConfigValid(const waveform_config_t *config)
{
    if (config == NULL)
        return false;
    if (config->post_ms < WAVEFORM_POST_MS_MIN || config->post_ms > WAVEFORM_POST_MS_MAX)
        return false;
    if (config->dc_shift < WAVEFORM_DC_SHIFT_MIN || config->dc_shift > WAVEFORM_DC_SHIFT_MAX)
        return false;
    if (config->rms_points != 4U && config->rms_points != 8U && config->rms_points != 16U)
        return false;
    if (config->min_rms < WAVEFORM_MIN_RMS_MIN || config->min_rms > WAVEFORM_MIN_RMS_MAX)
        return false;
    if (config->noise_mult_q8 < WAVEFORM_NOISE_MULT_MIN_Q8 ||
        config->noise_mult_q8 > WAVEFORM_NOISE_MULT_MAX_Q8)
        return false;
    if (config->confirm_points < WAVEFORM_CONFIRM_MIN || config->confirm_points > WAVEFORM_CONFIRM_MAX)
        return false;
    return true;
}

bool WaveformRecorder_Arm(const waveform_config_t *config, uint32_t segment)
{
    waveform_private_t fresh;
    uint32_t i;
    if (!WaveformRecorder_ConfigValid(config) || s_waveform_private.state != WAVEFORM_STATE_IDLE)
        return false;
    fresh = (waveform_private_t){0};
    fresh.config = *config;
    fresh.post_points = config->post_ms * WAVEFORM_POST_POINTS_PER_MS;
    fresh.points = WAVEFORM_PRE_POINTS + fresh.post_points;
    fresh.state = WAVEFORM_STATE_WARMUP;
    fresh.reason = WAVEFORM_REASON_NONE;
    fresh.armed_segment = segment;
    fresh.crc_state = WAVEFORM_CRC32_INIT;
    fresh.min_code = 4095U;
    fresh.max_code = 0U;
    s_waveform_private = fresh;
    for (i = 0U; i < WAVEFORM_RMS_HISTORY_MAX; ++i)
        s_waveform_rms_history[i] = 0U;
    return true;
}

void WaveformRecorder_Abort(waveform_reason_t reason)
{
    uint32_t state = s_waveform_private.state;
    /* FINALIZING/READY 不受理取消；ABORTED 保留首个原因，不被后续取消改写。 */
    if (state != WAVEFORM_STATE_WARMUP && state != WAVEFORM_STATE_ARMED &&
        state != WAVEFORM_STATE_POST)
        return;
    s_waveform_private.state = WAVEFORM_STATE_ABORTED;
    s_waveform_private.reason = (uint32_t)reason;
}

bool WaveformRecorder_Release(void)
{
    uint32_t state = s_waveform_private.state;
    if (state != WAVEFORM_STATE_READY && state != WAVEFORM_STATE_ABORTED)
        return false;
    s_waveform_private.state = WAVEFORM_STATE_IDLE;
    s_waveform_private.reason = WAVEFORM_REASON_NONE;
    s_waveform_private.warm_count = 0U;
    s_waveform_private.warmed = 0U;
    s_waveform_private.post_progress = 0U;
    s_waveform_private.sample_count = 0U;
    return true;
}

static void WaveformRecorder_StartFinalize(void)
{
    waveform_private_t *p = &s_waveform_private;
    p->state = WAVEFORM_STATE_FINALIZING;
    p->window_first = p->trigger_k - WAVEFORM_PRE_POINTS;
    p->first_tick = p->tick_base + p->window_first;
    p->oldest_offset = (uint32_t)(p->window_first % p->points);
    p->crc_state = WAVEFORM_CRC32_INIT;
    p->crc_index = 0U;
    p->crc_final = 0U;
    p->min_code = 4095U;
    p->max_code = 0U;
}

static void WaveformRecorder_FinishWarmup(void)
{
    waveform_private_t *p = &s_waveform_private;
    uint64_t n = p->warm_count;
    uint64_t sum = p->warm_sum, sum_sq = p->warm_sum_sq;
    uint64_t num = n * sum_sq - sum * sum;
    uint64_t den = n * n;
    uint64_t var_q16, rms_q8, floor_q8, scaled;
    p->warmed = 1U;
    p->dc_q16 = (uint32_t)(((sum << WAVEFORM_Q16_BITS) + n / 2U) / n);
    /* 方差保留Q16（商余数分开缩放，避免中间量超u64）。 */
    var_q16 = ((num / den) << WAVEFORM_Q16_BITS) + (((num % den) << WAVEFORM_Q16_BITS) / den);
    rms_q8 = WaveformRecorder_Isqrt64(var_q16);
    p->noise_rms_q8 = (uint32_t)rms_q8;
    floor_q8 = (uint64_t)p->config.min_rms << 8U;
    scaled = (rms_q8 * (uint64_t)p->config.noise_mult_q8 + 128U) >> 8U;
    p->threshold_q8 = (uint32_t)(scaled > floor_q8 ? scaled : floor_q8);
    /* 预热后重新填满短RMS窗，旧历史不沿用。 */
    p->rms_index = 0U;
    p->rms_count = 0U;
    p->rms_sum = 0U;
}

static void WaveformRecorder_UpdateDc(int64_t e_q16)
{
    waveform_private_t *p = &s_waveform_private;
    p->dc_q16 = (uint32_t)((int64_t)p->dc_q16 +
                           WaveformRecorder_RoundShift(e_q16, p->config.dc_shift));
}

/* ARMED（以及预热后RMS重填）逐点处理：DC跟踪、RMS窗、候选与确认。
 * RMS历史保存 Q4 残差平方 (=残差码² × 256)；
 * 越限条件等价于 E > rms_points × threshold_q8² / 256，
 * 即 (E << 8) > rms_points × threshold_q8 × threshold_q8，全整数且不产生逐点开方。 */
static void WaveformRecorder_ProcessArmedSample(uint64_t index, uint32_t code)
{
    waveform_private_t *p = &s_waveform_private;
    int64_t e_q16 = ((int64_t)code << WAVEFORM_Q16_BITS) - (int64_t)p->dc_q16;
    int64_t r_q4 = WaveformRecorder_RoundShift(e_q16, WAVEFORM_RESIDUAL_Q4_SHIFT);
    uint32_t squared;
    bool exceed;
    if (r_q4 > WAVEFORM_RESIDUAL_Q4_MAX || r_q4 < -WAVEFORM_RESIDUAL_Q4_MAX) {
        WaveformRecorder_Abort(WAVEFORM_REASON_INTERNAL);
        return;
    }
    squared = (uint32_t)(r_q4 * r_q4);
    if (p->rms_count < p->config.rms_points) {
        s_waveform_rms_history[p->rms_index] = squared;
        p->rms_index = (p->rms_index + 1U) % p->config.rms_points;
        ++p->rms_count;
        p->rms_sum += squared;
        if (p->rms_count < p->config.rms_points) {
            WaveformRecorder_UpdateDc(e_q16);
            return;
        }
    } else {
        p->rms_sum -= s_waveform_rms_history[p->rms_index];
        s_waveform_rms_history[p->rms_index] = squared;
        p->rms_index = (p->rms_index + 1U) % p->config.rms_points;
        p->rms_sum += squared;
    }
    if (p->state == WAVEFORM_STATE_WARMUP) {
        if (p->sample_count <= WAVEFORM_PRE_POINTS) {
            WaveformRecorder_UpdateDc(e_q16);
            return;
        }
        p->state = WAVEFORM_STATE_ARMED; /* RMS窗填满且前窗足够，发布ARMED */
    }
    exceed = (p->rms_sum << 8U) >
             ((uint64_t)p->config.rms_points * (uint64_t)p->threshold_q8 * (uint64_t)p->threshold_q8);
    if (exceed) {
        if (p->candidate_active == 0U) {
            p->candidate_active = 1U;
            p->candidate_count = 1U;
            p->candidate_start = index;
        } else {
            ++p->candidate_count;
        }
        if (p->candidate_count >= p->config.confirm_points) {
            uint32_t span;
            p->trigger_k = p->candidate_start;
            p->state = WAVEFORM_STATE_POST;
            span = (uint32_t)(index - p->trigger_k) + 1U;
            p->post_progress = span > p->post_points ? p->post_points : span;
            if (index >= p->trigger_k + p->post_points - 1U)
                WaveformRecorder_StartFinalize();
        }
        /* 候选期间冻结直流，不更新DC。 */
        return;
    }
    if (p->candidate_active != 0U) {
        /* 中途跌回门限：清候选并恢复DC跟踪。 */
        p->candidate_active = 0U;
        p->candidate_count = 0U;
    }
    WaveformRecorder_UpdateDc(e_q16);
}

static void WaveformRecorder_ProcessPostSample(uint64_t index)
{
    waveform_private_t *p = &s_waveform_private;
    uint64_t span = index - p->trigger_k + 1U;
    p->post_progress = span > p->post_points ? p->post_points : (uint32_t)span;
    if (index >= p->trigger_k + p->post_points - 1U)
        WaveformRecorder_StartFinalize();
}

void WaveformRecorder_AddSamples(uint64_t first, uint32_t segment, uint32_t count,
                                 uint64_t first_trigger_tick, const uint16_t *samples)
{
    waveform_private_t *p = &s_waveform_private;
    uint32_t i;
    if (samples == NULL || count == 0U)
        return;
    if (p->state != WAVEFORM_STATE_WARMUP && p->state != WAVEFORM_STATE_ARMED &&
        p->state != WAVEFORM_STATE_POST)
        return;
    if (segment != p->armed_segment) {
        WaveformRecorder_Abort(WAVEFORM_REASON_SEGMENT);
        return;
    }
    if (p->base_set == 0U) {
        p->base_set = 1U;
        p->expected_next = first;
        /* 每样本一个10 us硬件tick：tick(index) = tick_base + index。 */
        p->tick_base = first_trigger_tick - first;
    }
    if (first != p->expected_next) {
        WaveformRecorder_Abort(WAVEFORM_REASON_SEQUENCE);
        return;
    }
    for (i = 0U; i < count; ++i) {
        uint64_t index = first + i;
        uint32_t code = samples[i];
        if (code > 4095U) {
            WaveformRecorder_Abort(WAVEFORM_REASON_INTERNAL);
            return;
        }
        if (p->state != WAVEFORM_STATE_WARMUP && p->state != WAVEFORM_STATE_ARMED &&
            p->state != WAVEFORM_STATE_POST)
            break; /* 本切片内已冻结或中止：其余样本不再写环 */
        g_waveform_ring[(uint32_t)(index % p->points)] = (uint16_t)code;
        ++p->sample_count;
        if (p->state == WAVEFORM_STATE_WARMUP && p->warmed == 0U) {
            p->warm_sum += code;
            p->warm_sum_sq += (uint64_t)code * code;
            ++p->warm_count;
            if (p->warm_count >= WAVEFORM_WARMUP_POINTS)
                WaveformRecorder_FinishWarmup();
        } else if (p->state == WAVEFORM_STATE_POST) {
            WaveformRecorder_ProcessPostSample(index);
        } else {
            WaveformRecorder_ProcessArmedSample(index, code);
        }
        if (p->state == WAVEFORM_STATE_ABORTED || p->state == WAVEFORM_STATE_FINALIZING ||
            p->state == WAVEFORM_STATE_READY)
            break;
    }
    p->expected_next = first + count;
}

void WaveformRecorder_Service(void)
{
    waveform_private_t *p = &s_waveform_private;
    uint32_t budget;
    if (p->state != WAVEFORM_STATE_FINALIZING)
        return;
    budget = WAVEFORM_CRC_CHUNK_BYTES / 2U;
    while (budget-- > 0U && p->crc_index < p->points) {
        uint32_t value = g_waveform_ring[p->crc_index];
        /* CRC覆盖物理顺序前N个半字的小端字节序。 */
        p->crc_state = WaveformRecorder_CrcByte(p->crc_state, (uint8_t)(value & 0xFFU));
        p->crc_state = WaveformRecorder_CrcByte(p->crc_state, (uint8_t)((value >> 8U) & 0xFFU));
        if (value < p->min_code)
            p->min_code = value;
        if (value > p->max_code)
            p->max_code = value;
        ++p->crc_index;
    }
    if (p->crc_index >= p->points) {
        p->crc_final = p->crc_state ^ WAVEFORM_CRC32_INIT;
        p->state = WAVEFORM_STATE_READY;
    }
}

waveform_state_t WaveformRecorder_State(void)
{
    return (waveform_state_t)s_waveform_private.state;
}

waveform_reason_t WaveformRecorder_Reason(void)
{
    return (waveform_reason_t)s_waveform_private.reason;
}

uint32_t WaveformRecorder_ProgressWarmup(void)
{
    if (s_waveform_private.state == WAVEFORM_STATE_IDLE)
        return 0U;
    if (s_waveform_private.warmed != 0U)
        return WAVEFORM_WARMUP_POINTS;
    return s_waveform_private.warm_count;
}

uint32_t WaveformRecorder_ProgressPost(void)
{
    if (s_waveform_private.state == WAVEFORM_STATE_IDLE)
        return 0U;
    return s_waveform_private.post_progress;
}

uint32_t WaveformRecorder_SampleCount(void)
{
    if (s_waveform_private.state == WAVEFORM_STATE_IDLE)
        return 0U;
    return s_waveform_private.sample_count;
}

void WaveformRecorder_GetDescriptor(waveform_descriptor_t *result)
{
    if (result == NULL)
        return;
    *result = (waveform_descriptor_t){0};
    result->window_first = s_waveform_private.window_first;
    result->trigger_abs = s_waveform_private.trigger_k;
    result->first_tick = s_waveform_private.first_tick;
    result->points = s_waveform_private.points;
    result->oldest_offset = s_waveform_private.oldest_offset;
    result->trigger_index = WAVEFORM_PRE_POINTS;
    result->post_points = s_waveform_private.post_points;
    result->crc32 = s_waveform_private.crc_final;
    result->min_code = s_waveform_private.min_code;
    result->max_code = s_waveform_private.max_code;
    result->dc_q16 = s_waveform_private.dc_q16;
    result->noise_rms_q8 = s_waveform_private.noise_rms_q8;
    result->threshold_q8 = s_waveform_private.threshold_q8;
    result->config = s_waveform_private.config;
}
