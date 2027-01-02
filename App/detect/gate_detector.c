#include "gate_detector.h"
#include <limits.h>
#include <stddef.h>
#include <string.h>

/* ---------------- 定点与数值辅助 ---------------- */
static int64_t FloorDiv64(int64_t a, int64_t b)
{
    /* b > 0，向下取整（C 整数除法向零截断不能直接用于负坐标/负滤波结果）。 */
    if (a >= 0) return a / b;
    return -(((-a) + b - 1) / b);
}

static int32_t RoundDiv64(int64_t a, int64_t b)
{
    if (b < 0) { a = -a; b = -b; }
    if (a >= 0) return (int32_t)((a + b / 2) / b);
    return (int32_t)(-(((-a) + b / 2) / b));
}

static uint64_t AbsU64(int64_t v)
{
    return (v < 0) ? (uint64_t)(-v) : (uint64_t)v;
}

static uint64_t Isqrt64(uint64_t value)
{
    uint64_t result = 0U;
    uint64_t bit = UINT64_C(1) << 62;
    while (bit > value) bit >>= 2;
    while (bit != 0U) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1) + bit;
        } else {
            result >>= 1;
        }
        bit >>= 2;
    }
    return result;
}

static inline __attribute__((always_inline)) int32_t Fir5Y(const int16_t x[5])
{
    /* x[] 为原始码转极性后 x=2048-raw（裁剪到 int16），窗口中心 x[2]。
     * s/128 为二进制精确系数；Python 参考 floor((s+64)/128)，负数必须 floor。 */
    int32_t s = 13 * ((int32_t)x[0] + (int32_t)x[4]) +
                30 * ((int32_t)x[1] + (int32_t)x[3]) +
                42 * (int32_t)x[2];
    int32_t num = s + 64;
    if (num >= 0) return num / 128;
    return -(((-num) + 127) / 128);
}

static int32_t Median5(const int32_t in[5])
{
    int32_t v[5];
    for (uint32_t i = 0U; i < 5U; ++i) v[i] = in[i];
    for (uint32_t i = 1U; i < 5U; ++i) {
        int32_t key = v[i];
        uint32_t j = i;
        while (j > 0U && v[j - 1U] > key) { v[j] = v[j - 1U]; --j; }
        v[j] = key;
    }
    return v[2];
}

static bool RelToAbs(uint64_t base, int64_t rel, uint64_t *out)
{
    if (rel >= 0) {
        uint64_t add = (uint64_t)rel;
        if (add > UINT64_MAX - base) return false;
        *out = base + add;
        return true;
    } else {
        uint64_t mag = (uint64_t)(-rel);
        if (mag > base) return false;
        *out = base - mag;
        return true;
    }
}

static int32_t RatioQ16(int32_t num, int32_t den)
{
    if (den == 0) return 0;
    int64_t scaled = (int64_t)num * 65536LL;
    int64_t divisor = den;
    if (divisor < 0) { scaled = -scaled; divisor = -divisor; }
    /* 分子可能本身就是 Q16；只对最终商饱和，不能提前丢弃其高位。 */
    int64_t result = (scaled >= 0) ? (scaled + divisor / 2) / divisor
                                 : -((-scaled + divisor / 2) / divisor);
    if (result > INT32_MAX) return INT32_MAX;
    if (result < INT32_MIN) return INT32_MIN;
    return (int32_t)result;
}

/* ---------------- 状态结构 ---------------- */
typedef struct {
    uint8_t active;
    uint8_t long_block;
    uint8_t has_processed;
    uint64_t start_k;
    uint64_t peak_k;
    uint64_t last_k;
    uint32_t run_len;
    int32_t peak_val; /* sign*d_sum，>0 */
} gate_cross_t;

typedef struct {
    uint64_t k;
    int32_t size_num; /* abs(d)*W = sign*d_sum > 0 */
    uint16_t order;
    int8_t sign;      /* +1 / -1 */
    uint8_t w;        /* 4 / 16 */
    uint8_t long_flag;
    uint8_t reserved;
} gate_peak_t;

enum {
    PH_LEVELS = 0,
    PH_CROSS_ENTRY,
    PH_CROSS_EXIT,
    PH_SHAPE_ENTRY,
    PH_SHAPE_EXIT,
    PH_INTERIOR,
    PH_DONE
};

typedef struct {
    uint8_t used;
    uint8_t phase;
    uint8_t cluster;
    uint8_t shape_edge;
    uint8_t shape_next;
    uint8_t scan_win_n;
    uint8_t scan_prev_valid;
    uint8_t scan_active;
    uint8_t scan_error;
    uint8_t long_flag;
    uint8_t ambiguous_flag;
    uint8_t reserved0;
    uint32_t sequence;
    uint32_t width0;
    int32_t offset;
    int32_t w_q16;
    uint64_t i;
    uint64_t j;
    int32_t level[4]; /* pre, top, end, post */
    int32_t rel_time[2][5];
    int32_t best_dist[5];
    int64_t shape_diff_sq[2];
    int32_t fill_above;
    int32_t fill_total;
    uint64_t scan_raw_next;
    uint64_t scan_c_lo;
    uint64_t scan_c_hi;
    uint64_t scan_prev_center;
    int16_t scan_win[5];
    int16_t scan_prev_y;
    uint8_t reserved1[2];
    gate_result_t result;
} gate_task_t;

typedef struct {
    const gate_profile_t *profile;
    gate_history_t history;
    bool initialized;
    bool profile_valid;
    bool started;
    bool warmed;
    uint32_t segment;
    uint64_t next_input_index;
    uint8_t fir_n;
    int16_t fir_x[5];
    int16_t y_ring[32];
    int32_t y_sum_right[2];
    int32_t y_sum_left[2];
    uint8_t y_sum_ready[2];
    uint32_t y_since_reset;
    gate_cross_t cross[4];
    gate_peak_t pending[GATE_PENDING_PEAKS];
    uint8_t pending_count;
    gate_peak_t last;
    bool last_valid;
    bool last_ambiguous;
    uint16_t peak_order;
    gate_task_t tasks[GATE_TASK_DEPTH];
    uint8_t task_head;
    uint8_t task_count;
    uint32_t sequence_counter;
    gate_detector_diag_t diag;
} gate_private_t;

static gate_private_t s_gate_detector;
_Static_assert(sizeof(gate_private_t) <= 2048U, "GateDetector private state exceeds 2048 B budget");

/* 前向声明 */
static void Task_Create(gate_private_t *p, uint64_t i, uint64_t j, uint8_t flags);
static void Task_Fail(gate_private_t *p, gate_task_t *t, gate_reason_t reason);

/* ---------------- 结果计数 ---------------- */
static void CountResult(gate_private_t *p, const gate_result_t *r)
{
    switch (r->classification) {
    case GATE_CLASS_CONFIRMED: ++p->diag.confirmed; break;
    case GATE_CLASS_SUSPECT: ++p->diag.suspect; break;
    case GATE_CLASS_MERGED: ++p->diag.merged; break;
    default: ++p->diag.rejected; break;
    }
    p->diag.last_result_reason = r->reason;
}

static void Task_Fail(gate_private_t *p, gate_task_t *t, gate_reason_t reason)
{
    if (t->phase == PH_DONE) return;
    t->result.classification = GATE_CLASS_REJECTED;
    t->result.reason = (uint8_t)reason;
    t->result.speed_valid = 0U;
    t->result.speed_reason = GATE_SPEED_NOT_AUTHORIZED;
    t->phase = PH_DONE;
    CountResult(p, &t->result);
}

/* ---------------- 峰值/配对 ---------------- */
static void Peak_Add(gate_private_t *p, uint64_t k, int sign, uint8_t w, int32_t size_num, uint8_t long_flag)
{
    if (p->pending_count >= GATE_PENDING_PEAKS) {
        ++p->diag.peak_overflow;
        p->last_ambiguous = true;
        return;
    }
    gate_peak_t *pk = &p->pending[p->pending_count++];
    pk->k = k;
    pk->size_num = size_num;
    pk->order = p->peak_order++;
    pk->sign = (int8_t)sign;
    pk->w = w;
    pk->long_flag = long_flag;
    pk->reserved = 0U;
    if (p->pending_count > p->diag.peak_pending_max) {
        p->diag.peak_pending_max = p->pending_count;
    }
    ++p->diag.candidates;
}

static int Peak_Compare(const gate_peak_t *a, const gate_peak_t *b)
{
    if (a->k != b->k) return (a->k < b->k) ? -1 : 1;
    if (a->sign != b->sign) return (a->sign < b->sign) ? -1 : 1;
    int64_t lhs = (int64_t)a->size_num * (int64_t)b->w;
    int64_t rhs = (int64_t)b->size_num * (int64_t)a->w;
    if (lhs != rhs) return (lhs < rhs) ? -1 : 1;
    if (a->order != b->order) return (a->order < b->order) ? -1 : 1;
    return 0;
}

static bool Peak_SizeGreater(const gate_peak_t *a, const gate_peak_t *b)
{
    return (int64_t)a->size_num * (int64_t)b->w >
           (int64_t)b->size_num * (int64_t)a->w;
}

static bool Peak_GuardSmaller(const gate_peak_t *a, const gate_peak_t *b, uint16_t guard_q8)
{
    /* a.size < (guard_q8/256) * b.size；两边乘分母避免浮点。 */
    int64_t lhs = (int64_t)a->size_num * (int64_t)b->w * 256LL;
    int64_t rhs = (int64_t)guard_q8 * (int64_t)b->size_num * (int64_t)a->w;
    return lhs < rhs;
}

static void Task_Create(gate_private_t *p, uint64_t i, uint64_t j, uint8_t flags)
{
    if (p->task_count >= GATE_TASK_DEPTH) {
        ++p->diag.task_overflow;
        p->last_ambiguous = true;
        return;
    }
    uint8_t idx = (uint8_t)((p->task_head + p->task_count) % GATE_TASK_DEPTH);
    gate_task_t *t = &p->tasks[idx];
    memset(t, 0, sizeof(*t));
    t->used = 1U;
    t->phase = PH_LEVELS;
    t->sequence = ++p->sequence_counter;
    t->i = i;
    t->j = j;
    t->width0 = (uint32_t)(j - i);
    uint32_t r = (3U * t->width0 + 12U) / 25U; /* round(0.12*width0) 无半整数 */
    t->offset = (r < 6U) ? 6 : (int32_t)r;
    t->long_flag = (uint8_t)((flags & GATE_RESULT_FLAG_LONG) != 0U);
    t->ambiguous_flag = (uint8_t)((flags & GATE_RESULT_FLAG_AMBIGUOUS) != 0U);
    for (uint32_t k = 0U; k < 2U; ++k)
        for (uint32_t li = 0U; li < 5U; ++li) t->rel_time[k][li] = INT32_MIN;
    gate_result_t *res = &t->result;
    res->algorithm_id = p->profile->algorithm_id;
    res->profile_id = p->profile->profile_id;
    res->optical_assembly_id = p->profile->optical_assembly_id;
    res->segment = p->segment;
    res->sequence = t->sequence;
    res->classification = GATE_CLASS_REJECTED;
    res->reason = GATE_REASON_INCOMPLETE;
    res->speed_reason = GATE_SPEED_PROFILE_INVALID;
    res->flags = (uint16_t)(flags & (GATE_RESULT_FLAG_LONG | GATE_RESULT_FLAG_AMBIGUOUS));
    if ((p->profile->flags & GATE_PROFILE_FLAG_SENSITIVE) != 0U)
        res->flags |= GATE_RESULT_FLAG_SENSITIVE;
    if ((p->profile->flags & GATE_PROFILE_FLAG_GUARD) != 0U)
        res->flags |= GATE_RESULT_FLAG_GUARDED;
    if ((p->profile->flags & GATE_PROFILE_FLAG_PROVISIONAL) != 0U)
        res->flags |= GATE_RESULT_FLAG_SPEED_PROVISIONAL;
    ++p->task_count;
    ++p->diag.pairs;
    ++p->diag.tasks_created;
}

static void Pair_Consume(gate_private_t *p, const gate_peak_t *pk)
{
    const gate_profile_t *prof = p->profile;
    if ((prof->flags & GATE_PROFILE_FLAG_GUARD) != 0U &&
        pk->sign < 0 && p->last_valid && p->last.sign > 0 &&
        pk->k >= p->last.k && pk->k - p->last.k <= prof->max_pair_gap &&
        Peak_GuardSmaller(pk, &p->last, prof->guard_ratio_q8)) {
        ++p->diag.guard_ignored;
        return;
    }
    if (p->last_valid && pk->sign == p->last.sign) {
        uint64_t gap = (pk->k >= p->last.k) ? (pk->k - p->last.k) : 0U;
        ++p->diag.merged_peaks;
        if (gap > 16U && gap <= prof->max_pair_gap) p->last_ambiguous = true;
        if (Peak_SizeGreater(pk, &p->last) || gap > prof->max_pair_gap) {
            uint8_t amb = (gap > prof->max_pair_gap) ? 0U : (uint8_t)(p->last_ambiguous ? 1U : 0U);
            uint8_t lng = (uint8_t)(p->last.long_flag | pk->long_flag);
            p->last = *pk;
            p->last.long_flag = lng;
            p->last_ambiguous = (amb != 0U);
        } else {
            if (pk->long_flag != 0U) p->last.long_flag = 1U;
        }
        return;
    }
    if (pk->sign < 0 && p->last_valid && p->last.sign > 0 &&
        pk->k >= p->last.k + prof->min_pair_gap &&
        pk->k - p->last.k <= prof->max_pair_gap) {
        uint8_t flags = 0U;
        if (p->last.long_flag != 0U || pk->long_flag != 0U) flags |= GATE_RESULT_FLAG_LONG;
        if (p->last_ambiguous) flags |= GATE_RESULT_FLAG_AMBIGUOUS;
        Task_Create(p, p->last.k, pk->k, flags);
    }
    p->last = *pk;
    p->last_valid = true;
    p->last_ambiguous = false;
}

static uint64_t Peaks_Watermark(const gate_private_t *p)
{
    uint64_t mark = UINT64_MAX;
    for (uint32_t g = 0U; g < 4U; ++g) {
        const gate_cross_t *m = &p->cross[g];
        uint64_t pos;
        if (m->active) pos = m->start_k;
        else if (m->long_block) pos = m->start_k;
        else if (m->has_processed) pos = m->last_k + 1U;
        else pos = 0U; /* 尚未处理过的生成器阻断所有提交 */
        if (pos < mark) mark = pos;
    }
    return mark;
}

static void Peaks_Commit(gate_private_t *p)
{
    if (p->pending_count == 0U) return;
    for (;;) {
        uint64_t mark = Peaks_Watermark(p);
        uint8_t best = 0xFFU;
        for (uint8_t idx = 0U; idx < p->pending_count; ++idx) {
            if (p->pending[idx].k >= mark) continue;
            if (best == 0xFFU || Peak_Compare(&p->pending[idx], &p->pending[best]) < 0) best = idx;
        }
        if (best == 0xFFU) break;
        gate_peak_t pk = p->pending[best];
        for (uint8_t j = best; j + 1U < p->pending_count; ++j)
            p->pending[j] = p->pending[j + 1U];
        --p->pending_count;
        Pair_Consume(p, &pk);
    }
}

static inline __attribute__((always_inline)) void Cross_Process(gate_private_t *p, uint8_t g,
                                                                 uint64_t k, int32_t d_sum)
{
    gate_cross_t *m = &p->cross[g];
    int sign = (g & 1U) ? -1 : 1;
    uint8_t w = (g < 2U) ? 4U : 16U;
    int32_t val = sign * d_sum; /* sign*d_sum */
    uint16_t thr = (w == 4U) ? p->profile->thr_w4_codes : p->profile->thr_w16_codes;
    bool above = val >= (int32_t)thr * (int32_t)w;
    m->last_k = k;
    m->has_processed = true;
    if (above) {
        if (m->active) {
            if (val > m->peak_val) { m->peak_val = val; m->peak_k = k; }
            if (m->run_len < UINT32_MAX) ++m->run_len;
            if (p->profile->max_exceed_points != 0U &&
                m->run_len >= p->profile->max_exceed_points) {
                Peak_Add(p, m->peak_k, sign, w, m->peak_val, 1U);
                ++p->diag.long_disturbance;
                m->active = 0U;
                m->long_block = 1U;
                m->run_len = 0U;
            }
        } else if (!m->long_block) {
            m->active = 1U;
            m->start_k = k;
            m->peak_k = k;
            m->peak_val = val;
            m->run_len = 1U;
        }
    } else {
        if (m->active) {
            Peak_Add(p, m->peak_k, sign, w, m->peak_val, 0U);
            m->active = 0U;
            m->run_len = 0U;
        }
        m->long_block = 0U;
    }
}

static void Stream_ClearRuntime(gate_private_t *p)
{
    p->warmed = false;
    p->fir_n = 0U;
    memset(p->fir_x, 0, sizeof(p->fir_x));
    memset(p->y_ring, 0, sizeof(p->y_ring));
    memset(p->y_sum_right, 0, sizeof(p->y_sum_right));
    memset(p->y_sum_left, 0, sizeof(p->y_sum_left));
    memset(p->y_sum_ready, 0, sizeof(p->y_sum_ready));
    p->y_since_reset = 0U;
    memset(p->cross, 0, sizeof(p->cross));
    p->pending_count = 0U;
    memset(p->pending, 0, sizeof(p->pending));
    p->last_valid = false;
    p->last_ambiguous = false;
    memset(&p->last, 0, sizeof(p->last));
    p->peak_order = 0U;
    /* 中止未完成/未取走的精算任务，保留已弹出结果在应用侧。 */
    for (uint32_t i = 0U; i < p->task_count; ++i) {
        uint8_t idx = (uint8_t)((p->task_head + i) % GATE_TASK_DEPTH);
        if (p->tasks[idx].used && p->tasks[idx].phase != PH_DONE) ++p->diag.task_aborted;
    }
    memset(p->tasks, 0, sizeof(p->tasks));
    p->task_head = 0U;
    p->task_count = 0U;
    p->sequence_counter = 0U;
}

/* ---------------- 历史扫描器 ---------------- */
static void Scanner_Start(gate_task_t *t, uint64_t center_lo, uint64_t center_hi)
{
    t->scan_active = 1U;
    t->scan_c_lo = center_lo;
    t->scan_c_hi = center_hi;
    t->scan_raw_next = center_lo - 2U; /* 调用方保证 center_lo >= 2 */
    t->scan_win_n = 0U;
    memset(t->scan_win, 0, sizeof(t->scan_win));
    t->scan_prev_valid = 0U;
    t->scan_prev_y = 0;
    t->scan_prev_center = 0U;
    t->scan_error = 0U;
}

static int32_t Shape_CoordRelValue(const gate_task_t *t, uint8_t edge, uint32_t idx)
{
    int32_t grid = -24 + 3 * (int32_t)idx; /* (-0.12 + 0.015*i) = grid/200 */
    int64_t off = RoundDiv64((int64_t)grid * (int64_t)t->w_q16, 200LL);
    return (int32_t)((int64_t)t->rel_time[edge][2] + off);
}

static void Task_StartCross(gate_private_t *p, gate_task_t *t, uint8_t edge)
{
    int64_t krel = (edge == 0U) ? 0LL : (int64_t)t->width0;
    int64_t lo_rel = krel - (int64_t)t->offset - 2LL;
    int64_t hi_rel = krel + (int64_t)t->offset + 2LL;
    uint64_t c_lo, c_hi;
    if (!RelToAbs(t->i, lo_rel, &c_lo) || !RelToAbs(t->i, hi_rel, &c_hi) || c_lo < 2U) {
        Task_Fail(p, t, GATE_REASON_INCOMPLETE);
        return;
    }
    for (uint32_t li = 0U; li < 5U; ++li) {
        t->best_dist[li] = INT32_MAX;
        t->rel_time[edge][li] = INT32_MIN;
    }
    Scanner_Start(t, c_lo, c_hi);
    t->phase = (edge == 0U) ? PH_CROSS_ENTRY : PH_CROSS_EXIT;
}

static void Task_StartShape(gate_private_t *p, gate_task_t *t, uint8_t edge)
{
    int32_t c0 = Shape_CoordRelValue(t, edge, 0U);
    int32_t c1 = Shape_CoordRelValue(t, edge, 16U);
    int64_t f0 = FloorDiv64((int64_t)c0, 65536LL);
    int64_t f1 = FloorDiv64((int64_t)c1, 65536LL);
    uint64_t lo, hi;
    if (!RelToAbs(t->i, f0, &lo) || !RelToAbs(t->i, f1 + 1LL, &hi) || lo < 2U) {
        Task_Fail(p, t, GATE_REASON_INCOMPLETE);
        return;
    }
    t->shape_edge = edge;
    t->shape_next = 0U;
    t->shape_diff_sq[edge] = 0;
    Scanner_Start(t, lo, hi);
    t->phase = (edge == 0U) ? PH_SHAPE_ENTRY : PH_SHAPE_EXIT;
}

static void Task_StartInterior(gate_private_t *p, gate_task_t *t)
{
    int64_t w = (int64_t)t->w_q16;
    int64_t margin = RoundDiv64(15LL * w, 100LL);
    int64_t start_rel = (int64_t)t->rel_time[0][2] + margin;
    int64_t end_rel = (int64_t)t->rel_time[1][2] - margin;
    int64_t start_abs_rel = -FloorDiv64(-start_rel, 65536LL); /* ceil */
    int64_t stop_abs_rel = FloorDiv64(end_rel, 65536LL);
    uint64_t c_lo, c_stop;
    if (!RelToAbs(t->i, start_abs_rel, &c_lo) || !RelToAbs(t->i, stop_abs_rel, &c_stop) ||
        c_stop <= c_lo || c_lo < 2U) {
        Task_Fail(p, t, GATE_REASON_INTERIOR);
        return;
    }
    t->fill_above = 0;
    t->fill_total = 0;
    Scanner_Start(t, c_lo, c_stop - 1U);
    t->phase = PH_INTERIOR;
}

/* 返回 true 表示当前阶段扫描在样本中心处完成 */
static bool Task_OnY(gate_private_t *p, gate_task_t *t, uint64_t center, int32_t y)
{
    (void)p;
    if (t->phase == PH_CROSS_ENTRY || t->phase == PH_CROSS_EXIT) {
        uint8_t edge = (t->phase == PH_CROSS_ENTRY) ? 0U : 1U;
        if (t->scan_prev_valid && center > 0U) {
            uint64_t bracket_abs = t->scan_prev_center;
            int64_t bracket_rel = (int64_t)bracket_abs - (int64_t)t->i;
            int64_t coarse_rel = (edge == 0U) ? 0LL : (int64_t)t->width0;
            int64_t near2 = 2LL * coarse_rel - 1LL; /* 2*(k-0.5) */
            int32_t a = t->level[edge == 0U ? 0U : 2U];
            int32_t b = t->level[edge == 0U ? 1U : 3U];
            int dir = (edge == 0U) ? 1 : -1;
            int32_t yj = (int32_t)t->scan_prev_y;
            for (uint32_t li = 0U; li < 5U; ++li) {
                int32_t pnum = 2 * (int32_t)li + 1;
                int32_t level10 = 10 * a + pnum * (b - a);
                int32_t d0 = dir * (10 * yj - level10);
                int32_t d1 = dir * (10 * y - level10);
                if (d0 <= 0 && d1 > 0) {
                    int64_t dist = (int64_t)AbsU64(2LL * bracket_rel - near2);
                    if (dist < (int64_t)t->best_dist[li]) {
                        int32_t num = level10 - 10 * yj;
                        int32_t den = 10 * (y - yj);
                        int32_t frac = RoundDiv64((int64_t)num * 65536LL, (int64_t)den);
                        if (frac < 0) frac = 0;
                        if (frac > 65535) frac = 65535;
                        int64_t rel = bracket_rel * 65536LL + (int64_t)frac;
                        if (rel <= INT32_MAX && rel >= INT32_MIN + 1) {
                            t->best_dist[li] = (int32_t)dist;
                            t->rel_time[edge][li] = (int32_t)rel;
                        }
                    }
                }
            }
        }
        t->scan_prev_y = (int16_t)y;
        t->scan_prev_center = center;
        t->scan_prev_valid = 1U;
        return (center == t->scan_c_hi);
    }
    if (t->phase == PH_SHAPE_ENTRY || t->phase == PH_SHAPE_EXIT) {
        uint8_t edge = t->shape_edge;
        if (t->scan_prev_valid && t->shape_next < GATE_PROFILE_TEMPLATE_POINTS) {
            while (t->shape_next < GATE_PROFILE_TEMPLATE_POINTS) {
                int32_t coord = Shape_CoordRelValue(t, edge, t->shape_next);
                int64_t fl = FloorDiv64((int64_t)coord, 65536LL);
                uint64_t abs_br;
                if (!RelToAbs(t->i, fl, &abs_br)) { t->scan_error = 1U; return true; }
                if (abs_br < t->scan_prev_center) { t->scan_error = 1U; return true; }
                if (abs_br > t->scan_prev_center) break;
                int32_t frac = (int32_t)((int64_t)coord - fl * 65536LL);
                int64_t yinterp = (int64_t)t->scan_prev_y * 65536LL +
                                  (int64_t)frac * ((int64_t)y - (int64_t)t->scan_prev_y);
                int32_t a = t->level[edge == 0U ? 0U : 2U];
                int32_t b = t->level[edge == 0U ? 1U : 3U];
                int64_t num = yinterp - (int64_t)a * 65536LL;
                int32_t den = 4 * (b - a);
                if (den == 0) { t->scan_error = 1U; return true; }
                int32_t norm = RoundDiv64(num, (int64_t)den);
                int32_t diff = norm - (int32_t)p->profile->template_q14[edge][t->shape_next];
                int64_t sq = (int64_t)diff * (int64_t)diff;
                if (t->shape_diff_sq[edge] < INT64_MAX - sq) t->shape_diff_sq[edge] += sq;
                ++t->shape_next;
            }
            if (t->shape_next >= GATE_PROFILE_TEMPLATE_POINTS) return true;
        }
        t->scan_prev_y = (int16_t)y;
        t->scan_prev_center = center;
        t->scan_prev_valid = 1U;
        return false;
    }
    if (t->phase == PH_INTERIOR) {
        if (center >= t->scan_c_lo && center <= t->scan_c_hi) {
            int32_t a = t->level[0];
            int32_t b = t->level[1];
            int32_t a1 = b - a;
            /* 阈值 pre + (fill_ratio_q8/256)*a1；同分母比较 256*y > 256*pre + ratio*a1。 */
            int64_t lhs = 256LL * (int64_t)y;
            int64_t rhs = 256LL * (int64_t)a + (int64_t)p->profile->fill_ratio_q8 * (int64_t)a1;
            ++t->fill_total;
            if (lhs > rhs) ++t->fill_above;
            return (center == t->scan_c_hi);
        }
        return false;
    }
    return false;
}

typedef enum { STEP_BUSY = 0, STEP_PROGRESS, STEP_PHASE, STEP_DONE } step_result_t;

static step_result_t Scanner_Step(gate_private_t *p, gate_task_t *t)
{
    if (p->history.read == NULL) {
        Task_Fail(p, t, GATE_REASON_HISTORY_EXPIRED);
        return STEP_DONE;
    }
    if (!t->scan_active) return STEP_PHASE;
    uint64_t last_raw = t->scan_c_hi + 2U;
    if (t->scan_raw_next > last_raw) { t->scan_active = 0U; return STEP_PHASE; }
    uint64_t remaining = last_raw - t->scan_raw_next + 1U;
    uint16_t want = (remaining > GATE_HISTORY_CHUNK) ? (uint16_t)GATE_HISTORY_CHUNK : (uint16_t)remaining;
    uint16_t raw[GATE_HISTORY_CHUNK];
    uint16_t got = 0U;
    gate_history_status_t status = p->history.read(p->history.context, t->scan_raw_next,
                                                    want, raw, &got);
    if (status == GATE_HIST_BUSY) {
        ++p->diag.history_busy;
        return STEP_BUSY;
    }
    if (status != GATE_HIST_OK || got == 0U || got > want) {
        ++p->diag.history_expired;
        Task_Fail(p, t, GATE_REASON_HISTORY_EXPIRED);
        return STEP_DONE;
    }
    for (uint16_t idx = 0U; idx < got; ++idx) {
        uint64_t n = t->scan_raw_next++;
        int16_t x = (int16_t)(2048 - (int32_t)raw[idx]);
        if (t->scan_win_n < 5U) {
            t->scan_win[t->scan_win_n++] = x;
        } else {
            for (uint32_t k = 0U; k < 4U; ++k) t->scan_win[k] = t->scan_win[k + 1U];
            t->scan_win[4] = x;
        }
        if (t->scan_win_n == 5U) {
            if (n < 2U) continue;
            uint64_t center = n - 2U;
            int32_t y = Fir5Y(t->scan_win);
            bool finished = Task_OnY(p, t, center, y);
            if (finished) {
                t->scan_active = 0U;
                return STEP_PHASE;
            }
        }
    }
    return STEP_PROGRESS;
}

/* ---------------- 速度与最终分类 ---------------- */
static void Task_ComputeSpeed(gate_private_t *p, gate_task_t *t)
{
    const gate_profile_t *prof = p->profile;
    gate_result_t *res = &t->result;
    int32_t w = t->w_q16;
    int32_t delta = (int32_t)prof->delta_q16_samples;
    res->speed_valid = 0U;
    res->speed_mm_s = 0U;
    res->flags &= (uint16_t)~(GATE_RESULT_FLAG_SPEED_CANDIDATE |
                              GATE_RESULT_FLAG_SPEED_FORMAL);
    if ((int64_t)w < (int64_t)prof->width_min_q16 ||
        (int64_t)w > (int64_t)prof->width_max_q16) {
        res->speed_reason = GATE_SPEED_WIDTH_DOMAIN;
        return;
    }
    if ((int64_t)w <= (int64_t)delta) {
        res->speed_reason = GATE_SPEED_DELTA_GE_WIDTH;
        return;
    }
    int64_t numer = (int64_t)prof->length_um_q16 * 100LL;
    int64_t denom = (int64_t)w - (int64_t)delta;
    int64_t speed = (numer + denom / 2LL) / denom;
    if (speed < (int64_t)prof->speed_min_mm_s || speed > (int64_t)prof->speed_max_mm_s) {
        res->speed_reason = GATE_SPEED_OUT_OF_RANGE;
        return;
    }
    res->speed_mm_s = (uint32_t)speed;
    res->speed_valid = 1U;
    res->flags |= GATE_RESULT_FLAG_SPEED_CANDIDATE;
    if (GateProfile_SpeedAuthorized(prof)) {
        res->speed_reason = GATE_SPEED_VALID;
        res->flags |= GATE_RESULT_FLAG_SPEED_FORMAL;
    } else if (GateProfile_IsProvisional(prof)) {
        res->speed_reason = GATE_SPEED_PROVISIONAL;
    } else {
        res->speed_reason = GATE_SPEED_NOT_AUTHORIZED;
    }
}

static void Task_Finalize(gate_private_t *p, gate_task_t *t)
{
    const gate_profile_t *prof = p->profile;
    gate_result_t *res = &t->result;
    int32_t w = t->w_q16;
    res->w_q16 = w;
    int64_t e0 = t->rel_time[0][0], e1 = t->rel_time[0][1], e2 = t->rel_time[0][2];
    int64_t e3 = t->rel_time[0][3], e4 = t->rel_time[0][4];
    int64_t x0 = t->rel_time[1][0], x1 = t->rel_time[1][1], x2 = t->rel_time[1][2];
    int64_t x3 = t->rel_time[1][3], x4 = t->rel_time[1][4];
    (void)e1; (void)e3; (void)x1; (void)x3;
    int64_t w30 = x3 - e1; /* widths[1] = exit70? 按 Python 反向配对定义 */
    int64_t w70 = x1 - e3;
    res->w30_q16 = (int32_t)w30;
    res->w70_q16 = (int32_t)w70;
    int64_t w357_sum = (x3 - e1) + (x2 - e2) + (x1 - e3);
    res->w357_q16 = RoundDiv64(w357_sum, 3LL);
    int64_t entry_dur = e4 - e0;
    int64_t exit_dur = x4 - x0;
    res->entry_dur_q16 = (int32_t)entry_dur;
    res->exit_dur_q16 = (int32_t)exit_dur;
    int32_t pre = t->level[0], top = t->level[1], end = t->level[2], post = t->level[3];
    res->pre_level = pre; res->top_level = top; res->end_level = end; res->post_level = post;
    int32_t a1 = top - pre;
    int32_t a2 = end - post;
    res->amp_in_q16 = a1 << 16;
    res->amp_out_q16 = a2 << 16;
    res->jump_ratio_q16 = RatioQ16(a2, a1);
    res->asymmetry_q16 = RatioQ16((int32_t)(exit_dur > INT32_MAX ? INT32_MAX : exit_dur),
                                  (int32_t)(entry_dur > INT32_MAX ? INT32_MAX : entry_dur));
    int64_t dur_sum = entry_dur + exit_dur;
    int64_t edge_scaled = (w > 0) ? ((dur_sum * 65536LL) / (2LL * (int64_t)w)) : 0;
    if (edge_scaled > INT32_MAX) edge_scaled = INT32_MAX;
    if (edge_scaled < INT32_MIN) edge_scaled = INT32_MIN;
    res->edge_ratio_q16 = (int32_t)edge_scaled;
    int64_t fill_q = (t->fill_total > 0)
        ? RoundDiv64((int64_t)t->fill_above * 65536LL, (int64_t)t->fill_total) : 0;
    if (fill_q > INT32_MAX) fill_q = INT32_MAX;
    res->fill_q16 = (int32_t)fill_q;
    res->drop_q16 = RatioQ16(top - end, a1);
    res->pre_to_post_q16 = RatioQ16(pre - post, a1);

    uint64_t sum0 = (uint64_t)(t->shape_diff_sq[0] > 0 ? t->shape_diff_sq[0] : 0);
    uint64_t sum1 = (uint64_t)(t->shape_diff_sq[1] > 0 ? t->shape_diff_sq[1] : 0);
    uint64_t max_sum = (sum0 > sum1) ? sum0 : sum1;
    uint64_t rms_scaled = (uint64_t)Isqrt64((max_sum << 4U) / 17U);
    if (rms_scaled > (uint64_t)INT32_MAX) rms_scaled = (uint64_t)INT32_MAX;
    res->shape_rms_q16 = (int32_t)rms_scaled;

    uint64_t in_q16 = t->i * 65536ULL + (uint64_t)(int64_t)t->rel_time[0][2];
    uint64_t out_q16 = t->i * 65536ULL + (uint64_t)(int64_t)t->rel_time[1][2];
    res->in_q16 = in_q16;
    res->out_q16 = out_q16;
    res->center_q16 = (in_q16 + out_q16 + 1ULL) / 2ULL;

    /* 全部判据由参数包门限（Q 格式）决定，不硬编码浮点阈值。 */
    uint64_t meansq_base = 17ULL << 28U;
    uint64_t max_rms_q8 = prof->shape_max_rms_q8;
    uint64_t rescue_rms_q8 = prof->shape_rescue_rms_q8;
    bool shape_ok = (max_sum * 65536ULL <=
                     meansq_base * max_rms_q8 * max_rms_q8);
    bool shape_rescue_ok = (max_sum * 65536ULL <=
                            meansq_base * rescue_rms_q8 * rescue_rms_q8);
    int64_t jump_min = prof->jump_ratio_min_q8;
    int64_t jump_max = prof->jump_ratio_max_q8;
    bool jump_in_range = ((int64_t)a2 * 256LL >= jump_min * (int64_t)a1) &&
                         ((int64_t)a2 * 256LL <= jump_max * (int64_t)a1);
    bool rescue_band = (4LL * (int64_t)a2 >= 3LL * (int64_t)a1) &&
                       (10LL * (int64_t)a2 <= 13LL * (int64_t)a1);
    bool can_rescue = ((prof->flags & GATE_PROFILE_FLAG_SENSITIVE) != 0U) &&
                      shape_rescue_ok && rescue_band;
    int32_t min_jump = can_rescue ? (int32_t)prof->rescue_min_jump_codes
                                  : (int32_t)prof->min_jump_codes;
    bool contrast_ok = (a1 >= min_jump && a2 >= min_jump);
    bool fill_relaxed = ((prof->flags & GATE_PROFILE_FLAG_SENSITIVE) != 0U) &&
                        ((int64_t)w > (int64_t)prof->width_relax_points * 65536LL) &&
                        (256LL * (int64_t)(top - end) >
                         (int64_t)prof->drop_relax_q8 * (int64_t)a1);
    int64_t fill_min_q8 = fill_relaxed ? (int64_t)prof->fill_relaxed_q8
                                       : (int64_t)prof->fill_min_q8;
    bool fill_ok = (t->fill_total > 0) &&
                   ((int64_t)t->fill_above * 256LL >=
                    fill_min_q8 * (int64_t)t->fill_total);
    bool asym_ok = (entry_dur > 0) &&
                   ((int64_t)exit_dur * 256LL >= (int64_t)prof->asymmetry_min_q8 * entry_dur) &&
                   ((int64_t)exit_dur * 256LL <= (int64_t)prof->asymmetry_max_q8 * entry_dur);
    bool edge_ok = (w > 0) &&
                   (dur_sum * 2048LL >= (int64_t)prof->edge_ratio_min_q12 * (int64_t)w) &&
                   (dur_sum * 2048LL <= (int64_t)prof->edge_ratio_max_q12 * (int64_t)w);
    int32_t pre_post = pre - post;
    bool tail_ok = (pre_post > (int32_t)prof->tail_min_codes) &&
                   ((int64_t)pre_post * 65536LL >
                    (int64_t)prof->tail_min_ratio_q16 * (int64_t)a1);
    res->tail_ok = tail_ok ? 1U : 0U;
    if (tail_ok) res->flags |= GATE_RESULT_FLAG_TAIL;
    else res->flags &= (uint16_t)~GATE_RESULT_FLAG_TAIL;

    if (!contrast_ok) {
        res->classification = GATE_CLASS_REJECTED;
        res->reason = GATE_REASON_CONTRAST;
    } else if (!jump_in_range) {
        res->classification = GATE_CLASS_REJECTED;
        res->reason = GATE_REASON_INTERIOR;
    } else if (!fill_ok) {
        if (shape_ok && asym_ok && edge_ok && tail_ok) {
            res->classification = GATE_CLASS_MERGED;
            res->reason = GATE_REASON_INTERIOR;
        } else {
            res->classification = GATE_CLASS_REJECTED;
            res->reason = GATE_REASON_INTERIOR;
        }
    } else if (!asym_ok || !edge_ok) {
        res->classification = GATE_CLASS_REJECTED;
        res->reason = GATE_REASON_EDGES;
    } else if (!shape_ok) {
        res->classification = GATE_CLASS_REJECTED;
        res->reason = GATE_REASON_SHAPE;
    } else {
        res->flags |= GATE_RESULT_FLAG_SHAPE_PASS;
        if ((t->long_flag != 0U) || ((t->result.flags & GATE_RESULT_FLAG_LONG) != 0U)) {
            res->classification = GATE_CLASS_SUSPECT;
            res->reason = GATE_REASON_LONG_DISTURBANCE;
        } else if (t->ambiguous_flag != 0U) {
            res->classification = GATE_CLASS_SUSPECT;
            res->reason = GATE_REASON_AMBIGUOUS;
        } else if (!tail_ok) {
            res->classification = GATE_CLASS_SUSPECT;
            res->reason = GATE_REASON_RECOVERY;
        } else {
            res->classification = GATE_CLASS_CONFIRMED;
            res->reason = GATE_REASON_NONE;
        }
    }
    Task_ComputeSpeed(p, t);
    t->phase = PH_DONE;
    CountResult(p, res);
}

static void Task_Step(gate_private_t *p, gate_task_t *t)
{
    switch (t->phase) {
    case PH_LEVELS: {
        if (p->history.read == NULL) {
            Task_Fail(p, t, GATE_REASON_HISTORY_EXPIRED);
            return;
        }
        int64_t rel;
        switch (t->cluster) {
        case 0U: rel = -(int64_t)t->offset; break;
        case 1U: rel = (int64_t)t->offset; break;
        case 2U: rel = (int64_t)t->width0 - (int64_t)t->offset; break;
        default: rel = (int64_t)t->width0 + (int64_t)t->offset; break;
        }
        uint64_t point;
        if (!RelToAbs(t->i, rel, &point) || point < 4U) {
            Task_Fail(p, t, GATE_REASON_INCOMPLETE);
            return;
        }
        uint16_t raw[9];
        uint16_t got = 0U;
        gate_history_status_t status = p->history.read(p->history.context, point - 4U,
                                                        9U, raw, &got);
        if (status == GATE_HIST_BUSY) {
            ++p->diag.history_busy;
            return;
        }
        if (status != GATE_HIST_OK) {
            ++p->diag.history_expired;
            Task_Fail(p, t, GATE_REASON_HISTORY_EXPIRED);
            return;
        }
        if (got < 9U) {
            /* 该局部电平所需历史尚未全部到达：等待流推进，不推进/不失败。 */
            ++p->diag.history_busy;
            return;
        }
        int16_t x[9];
        for (uint32_t i = 0U; i < 9U; ++i) x[i] = (int16_t)(2048 - (int32_t)raw[i]);
        int32_t yv[5];
        for (uint32_t d = 0U; d < 5U; ++d) yv[d] = Fir5Y(&x[d]);
        t->level[t->cluster] = Median5(yv);
        ++t->cluster;
        if (t->cluster == 4U) {
            if (!(t->level[1] > t->level[0] && t->level[3] < t->level[2])) {
                Task_Fail(p, t, GATE_REASON_LEVEL_INVALID);
                return;
            }
            Task_StartCross(p, t, 0U);
        }
        return;
    }
    case PH_CROSS_ENTRY:
    case PH_CROSS_EXIT: {
        step_result_t step = Scanner_Step(p, t);
        if (step == STEP_DONE || step == STEP_BUSY) return;
        if (step == STEP_PROGRESS) return;
        uint8_t edge = (t->phase == PH_CROSS_ENTRY) ? 0U : 1U;
        for (uint32_t li = 0U; li < 5U; ++li) {
            if (t->rel_time[edge][li] == INT32_MIN) {
                Task_Fail(p, t, GATE_REASON_INCOMPLETE);
                return;
            }
            if (li > 0U && t->rel_time[edge][li] <= t->rel_time[edge][li - 1U]) {
                Task_Fail(p, t, GATE_REASON_INCOMPLETE);
                return;
            }
        }
        if (edge == 0U) {
            Task_StartCross(p, t, 1U);
        } else {
            int64_t w = (int64_t)t->rel_time[1][2] - (int64_t)t->rel_time[0][2];
            if (w < (int64_t)p->profile->min_width_points * 65536LL ||
                w > (int64_t)p->profile->max_width_points * 65536LL) {
                Task_Fail(p, t, GATE_REASON_WIDTH_RANGE);
                return;
            }
            t->w_q16 = (int32_t)w;
            Task_StartShape(p, t, 0U);
        }
        return;
    }
    case PH_SHAPE_ENTRY:
    case PH_SHAPE_EXIT: {
        step_result_t step = Scanner_Step(p, t);
        if (step == STEP_DONE || step == STEP_BUSY || step == STEP_PROGRESS) return;
        if (t->scan_error != 0U || t->shape_next < GATE_PROFILE_TEMPLATE_POINTS) {
            Task_Fail(p, t, GATE_REASON_INCOMPLETE);
            return;
        }
        if (t->shape_edge == 0U) {
            Task_StartShape(p, t, 1U);
        } else {
            Task_StartInterior(p, t);
        }
        return;
    }
    case PH_INTERIOR: {
        step_result_t step = Scanner_Step(p, t);
        if (step == STEP_DONE || step == STEP_BUSY || step == STEP_PROGRESS) return;
        Task_Finalize(p, t);
        return;
    }
    default:
        return;
    }
}

/* ---------------- 公共 API ---------------- */
void GateDetector_Init(const gate_profile_t *profile, const gate_history_t *history)
{
    memset(&s_gate_detector, 0, sizeof(s_gate_detector));
    s_gate_detector.profile = profile;
    if (history != NULL) s_gate_detector.history = *history;
    s_gate_detector.initialized = true;
    s_gate_detector.profile_valid = (profile != NULL && GateProfile_Validate(profile) == GATE_PROFILE_OK);
}

void GateDetector_SetHistory(const gate_history_t *history)
{
    if (history != NULL) s_gate_detector.history = *history;
    else memset(&s_gate_detector.history, 0, sizeof(s_gate_detector.history));
}

void GateDetector_Reset(void)
{
    Stream_ClearRuntime(&s_gate_detector);
    s_gate_detector.started = false;
    s_gate_detector.segment = 0U;
    s_gate_detector.next_input_index = 0U;
    memset(&s_gate_detector.diag, 0, sizeof(s_gate_detector.diag));
}

void GateDetector_SetSegment(uint32_t segment)
{
    if (s_gate_detector.started && segment != s_gate_detector.segment) {
        ++s_gate_detector.diag.discontinuity_resets;
        Stream_ClearRuntime(&s_gate_detector);
        s_gate_detector.started = false;
    }
    s_gate_detector.segment = segment;
}

bool GateDetector_OnSamples(uint32_t segment, uint64_t first_index,
                            const uint16_t *raw, uint32_t count)
{
    gate_private_t *p = &s_gate_detector;
    if (!p->initialized || !p->profile_valid || raw == NULL) return false;
    if (count == 0U) return true;
    if (!p->started) {
        p->started = true;
        p->segment = segment;
        p->next_input_index = first_index;
        Stream_ClearRuntime(p);
        ++p->diag.segments;
    } else if (segment != p->segment || first_index != p->next_input_index) {
        ++p->diag.discontinuity_resets;
        p->segment = segment;
        p->next_input_index = first_index;
        Stream_ClearRuntime(p);
        ++p->diag.segments;
    }
    p->diag.samples += count;
    uint64_t n = p->next_input_index;
    uint32_t filtered = 0U;
    for (uint32_t idx = 0U; idx < count; ++idx) {
        uint16_t code = raw[idx];
        if (code > 4095U) code = 4095U;
        int16_t x = (int16_t)(2048 - (int32_t)code);
        uint64_t sample_index = n++;
        if (p->fir_n < 5U) {
            p->fir_x[p->fir_n++] = x;
        } else {
            p->fir_x[0] = p->fir_x[1];
            p->fir_x[1] = p->fir_x[2];
            p->fir_x[2] = p->fir_x[3];
            p->fir_x[3] = p->fir_x[4];
            p->fir_x[4] = x;
        }
        if (p->fir_n < 5U) continue;
        if (sample_index < 2U) continue;
        uint64_t center = sample_index - 2U;
        int32_t y = Fir5Y(p->fir_x);
        ++filtered;
        /* 环形缓存 y（32点）与W4/W16 O(1)滑动窗和；展开双尺度更新，
         * 保持64点回调短于640µs实时预算，避免ADC环积压/时钟快照看门狗。 */
        uint32_t yidx = p->y_since_reset;
        int16_t old4r = 0, old4l = 0, old16r = 0, old16l = 0;
        if (yidx >= 8U) {
            old4r = p->y_ring[(yidx - 4U) & 31U];
            old4l = p->y_ring[(yidx - 8U) & 31U];
        }
        if (yidx >= 32U) {
            old16r = p->y_ring[(yidx - 16U) & 31U];
            old16l = p->y_ring[(yidx - 32U) & 31U];
        }
        p->y_ring[yidx & 31U] = (int16_t)y;
        ++p->y_since_reset;
        if (yidx == 7U) {
            int32_t sr = 0, sl = 0;
            for (uint32_t j = 0U; j < 4U; ++j) {
                sr += (int32_t)p->y_ring[(yidx - j) & 31U];
                sl += (int32_t)p->y_ring[(yidx - 4U - j) & 31U];
            }
            p->y_sum_right[0] = sr;
            p->y_sum_left[0] = sl;
            p->y_sum_ready[0] = 1U;
        } else if (yidx >= 8U) {
            p->y_sum_right[0] += (int32_t)y - (int32_t)old4r;
            p->y_sum_left[0] += (int32_t)old4r - (int32_t)old4l;
        }
        if (yidx == 31U) {
            int32_t sr = 0, sl = 0;
            for (uint32_t j = 0U; j < 16U; ++j) {
                sr += (int32_t)p->y_ring[(yidx - j) & 31U];
                sl += (int32_t)p->y_ring[(yidx - 16U - j) & 31U];
            }
            p->y_sum_right[1] = sr;
            p->y_sum_left[1] = sl;
            p->y_sum_ready[1] = 1U;
        } else if (yidx >= 32U) {
            p->y_sum_right[1] += (int32_t)y - (int32_t)old16r;
            p->y_sum_left[1] += (int32_t)old16r - (int32_t)old16l;
        }
        if (!p->warmed) {
            if (p->y_since_reset >= GATE_WARMUP_POINTS) {
                p->warmed = true;
                ++p->diag.warmups;
                memset(p->cross, 0, sizeof(p->cross));
            }
            continue;
        }
        if (p->y_sum_ready[0] != 0U) {
            int32_t d4 = p->y_sum_right[0] - p->y_sum_left[0];
            uint64_t k4 = center - 3U;
            Cross_Process(p, 0U, k4, d4);
            Cross_Process(p, 1U, k4, d4);
        }
        if (p->y_sum_ready[1] != 0U) {
            int32_t d16 = p->y_sum_right[1] - p->y_sum_left[1];
            uint64_t k16 = center - 15U;
            Cross_Process(p, 2U, k16, d16);
            Cross_Process(p, 3U, k16, d16);
        }
        if (p->pending_count != 0U) Peaks_Commit(p);
    }
    p->next_input_index = n;
    p->diag.filtered_points += filtered;
    return true;
}

void GateDetector_Service(void)
{
    gate_private_t *p = &s_gate_detector;
    if (!p->initialized || !p->profile_valid) return;
    for (uint32_t i = 0U; i < p->task_count; ++i) {
        uint8_t idx = (uint8_t)((p->task_head + i) % GATE_TASK_DEPTH);
        gate_task_t *t = &p->tasks[idx];
        if (t->used && t->phase != PH_DONE) {
            Task_Step(p, t);
            return;
        }
    }
}

bool GateDetector_PopResult(gate_result_t *result)
{
    gate_private_t *p = &s_gate_detector;
    if (p->task_count == 0U) return false;
    gate_task_t *t = &p->tasks[p->task_head];
    if (!t->used || t->phase != PH_DONE) return false;
    if (result != NULL) *result = t->result;
    t->used = 0U;
    memset(t, 0, sizeof(*t));
    p->task_head = (uint8_t)((p->task_head + 1U) % GATE_TASK_DEPTH);
    --p->task_count;
    ++p->diag.results_reported;
    return true;
}

bool GateDetector_HasWork(void)
{
    gate_private_t *p = &s_gate_detector;
    for (uint32_t i = 0U; i < p->task_count; ++i) {
        uint8_t idx = (uint8_t)((p->task_head + i) % GATE_TASK_DEPTH);
        if (p->tasks[idx].used && p->tasks[idx].phase != PH_DONE) return true;
    }
    return false;
}

const gate_detector_diag_t *GateDetector_Diagnostics(void)
{
    return &s_gate_detector.diag;
}

uint32_t GateDetector_StateSize(void)
{
    return (uint32_t)sizeof(gate_private_t);
}
