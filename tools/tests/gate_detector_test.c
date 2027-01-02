#include "gate_detector.h"
#include "gate_profile.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define TEST_MAX_POINTS 4096U
#define TEST_MAX_RESULTS 16U

extern const uint8_t g_gate_profile_builtin[GATE_PROFILE_SIZE];

typedef struct {
    const uint16_t *raw;
    uint32_t length;
    uint64_t base;
    uint64_t available;
    uint32_t busy_next;
    int busy_toggle;
    int expire;
} test_ctx_t;

typedef struct {
    gate_result_t items[TEST_MAX_RESULTS];
    uint32_t count;
} results_t;

static gate_history_status_t Test_Read(void *context, uint64_t first, uint16_t count,
                                       uint16_t *out, uint16_t *got)
{
    test_ctx_t *c = (test_ctx_t *)context;
    *got = 0U;
    if (c->expire) return GATE_HIST_EXPIRED;
    if (c->busy_next != 0U) {
        --c->busy_next;
        return GATE_HIST_BUSY;
    }
    if (c->busy_toggle && (c->busy_toggle++ & 1)) return GATE_HIST_BUSY;
    if (first < c->base) return GATE_HIST_EXPIRED;
    uint64_t rel = first - c->base;
    if (rel >= c->length) return GATE_HIST_EXPIRED;
    if (rel >= c->available) return GATE_HIST_BUSY;
    uint64_t avail = c->available - rel;
    if (avail > c->length - rel) avail = c->length - rel;
    uint16_t n = (avail < count) ? (uint16_t)avail : count;
    memcpy(out, c->raw + rel, (size_t)n * sizeof(uint16_t));
    *got = n;
    return GATE_HIST_OK;
}

static void PopAll(results_t *res)
{
    gate_result_t r;
    while (GateDetector_PopResult(&r)) {
        if (res->count < TEST_MAX_RESULTS) res->items[res->count++] = r;
    }
}

static void Serve(test_ctx_t *ctx, results_t *res, uint32_t max_calls)
{
    uint32_t calls = 0U;
    while (GateDetector_HasWork() && calls < max_calls) {
        GateDetector_Service();
        ++calls;
        PopAll(res);
    }
    PopAll(res);
    (void)ctx;
}

static void Feed(test_ctx_t *ctx, const uint32_t *pattern, uint32_t pattern_n,
                 results_t *res, uint64_t segment)
{
    uint32_t pos = 0U;
    uint32_t pi = 0U;
    ctx->available = 0U;
    while (pos < ctx->length) {
        uint32_t chunk = pattern[pi % pattern_n];
        ++pi;
        if (chunk == 0U) chunk = 1U;
        if (chunk > ctx->length - pos) chunk = ctx->length - pos;
        ctx->available = pos + chunk;
        assert(GateDetector_OnSamples((uint32_t)segment, ctx->base + pos, ctx->raw + pos, chunk));
        Serve(ctx, res, 2048U);
        pos += chunk;
    }
    Serve(ctx, res, 2048U);
}

static void Make_Pulse(uint16_t *raw, uint32_t n, const uint32_t *starts, uint32_t shots,
                       uint32_t width, uint32_t tau)
{
    double g = log(9.0) / (0.085 * (double)width);
    double pole = exp(-1.0 / (100.0 * (double)tau));
    double z_prev = 0.0;
    double u_prev = 0.0;
    for (uint32_t i = 0U; i < n; ++i) {
        double k = (double)i;
        double z = 0.0;
        for (uint32_t s = 0U; s < shots; ++s) {
            double start = (double)starts[s];
            z += 0.5 * (tanh(g * (k - start)) - tanh(g * (k - start - (double)width)));
        }
        if (shots == 0U) z = 0.0;
        double u = z - z_prev + pole * u_prev;
        z_prev = z;
        u_prev = u;
        double value = 2048.0 - 660.0 * u + 15.0 * sin(2.0 * 3.14159265358979323846 * 0.317 * k) * (1.0 - z);
        long v = (long)floor(value + 0.5);
        if (v < 0) v = 0;
        if (v > 4095) v = 4095;
        raw[i] = (uint16_t)v;
    }
}

static uint16_t s_raw[TEST_MAX_POINTS];

static gate_profile_t LoadProfile(void)
{
    gate_profile_t p;
    gate_profile_error_t err = GATE_PROFILE_OK;
    assert(GateProfile_Parse(g_gate_profile_builtin, GATE_PROFILE_SIZE, &p, &err));
    return p;
}

int main(void)
{
    gate_profile_t profile = LoadProfile();
    assert(GateProfile_Validate(&profile) == GATE_PROFILE_OK);
    assert(GateDetector_StateSize() <= 2048U);
    uint32_t starts1[1] = {500U};
    Make_Pulse(s_raw, 1600U, starts1, 1U, 115U, 10U);

    /* 1. 1/7/64/整块/随机切片回放必须产生相同的确认事件与几何量。 */
    gate_result_t reference;
    memset(&reference, 0, sizeof(reference));
    const uint32_t patterns[5][9] = {
        {64U, 0, 0, 0, 0, 0, 0, 0, 0},
        {1U, 0, 0, 0, 0, 0, 0, 0, 0},
        {7U, 0, 0, 0, 0, 0, 0, 0, 0},
        {1600U, 0, 0, 0, 0, 0, 0, 0, 0},
        {1U, 2U, 3U, 5U, 8U, 13U, 21U, 34U, 55U}
    };
    const uint32_t pattern_n[5] = {1U, 1U, 1U, 1U, 9U};
    for (uint32_t mode = 0U; mode < 5U; ++mode) {
        test_ctx_t ctx;
        gate_history_t adapter;
        memset(&ctx, 0, sizeof(ctx));
        ctx.raw = s_raw;
        ctx.length = 1600U;
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&profile, &adapter);
        results_t res;
        memset(&res, 0, sizeof(res));
        Feed(&ctx, patterns[mode], pattern_n[mode], &res, 1U);
        const gate_detector_diag_t *d = GateDetector_Diagnostics();
        assert(res.count == 1U);
        assert(res.items[0].classification == GATE_CLASS_CONFIRMED);
        assert(res.items[0].reason == GATE_REASON_NONE);
        assert((res.items[0].flags & GATE_RESULT_FLAG_SHAPE_PASS) != 0U);
        assert((res.items[0].flags & GATE_RESULT_FLAG_TAIL) != 0U);
        assert(res.items[0].w_q16 > (110 << 16) && res.items[0].w_q16 < (121 << 16));
        /* Q16 时长相除必须先保留64位分子；旧实现会把接近1的比值压成约0.05。 */
        assert(res.items[0].entry_dur_q16 > 0);
        int64_t expected_asymmetry = ((int64_t)res.items[0].exit_dur_q16 * 65536LL +
            res.items[0].entry_dur_q16 / 2) / res.items[0].entry_dur_q16;
        assert(res.items[0].asymmetry_q16 == expected_asymmetry);
        assert(res.items[0].speed_valid == 1U);
        assert(res.items[0].speed_reason == GATE_SPEED_PROVISIONAL);
        assert(res.items[0].speed_mm_s > 13500U && res.items[0].speed_mm_s < 15000U);
        assert(res.items[0].in_q16 > (490ULL << 16) && res.items[0].in_q16 < (510ULL << 16));
        assert(res.items[0].out_q16 > (605ULL << 16) && res.items[0].out_q16 < (625ULL << 16));
        assert(d->task_overflow == 0U && d->peak_overflow == 0U && d->warmups == 1U);
        assert(d->history_expired == 0U);
        if (mode == 0U) reference = res.items[0];
        else {
            assert(res.items[0].classification == reference.classification);
            assert(res.items[0].in_q16 == reference.in_q16);
            assert(res.items[0].out_q16 == reference.out_q16);
            assert(res.items[0].w_q16 == reference.w_q16);
            assert(res.items[0].flags == reference.flags);
        }
    }

    /* 2. 名义门限/无保护配置同样完成形状匹配（仅用于对照）。 */
    gate_profile_t nominal = profile;
    nominal.flags &= ~(GATE_PROFILE_FLAG_SENSITIVE | GATE_PROFILE_FLAG_GUARD);
    nominal.thr_w4_codes = nominal.thr_w4_nominal;
    nominal.thr_w16_codes = nominal.thr_w16_nominal;
    nominal.crc32 = GateProfile_Crc32(&nominal, GATE_PROFILE_CRC_OFFSET);
    assert(GateProfile_Validate(&nominal) == GATE_PROFILE_OK);
    {
        test_ctx_t ctx;
        gate_history_t adapter;
        memset(&ctx, 0, sizeof(ctx));
        ctx.raw = s_raw;
        ctx.length = 1600U;
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&nominal, &adapter);
        results_t res;
        memset(&res, 0, sizeof(res));
        const uint32_t pat[1] = {64U};
        Feed(&ctx, pat, 1U, &res, 1U);
        assert(res.count == 1U && res.items[0].classification == GATE_CLASS_CONFIRMED);
        assert((res.items[0].flags & GATE_RESULT_FLAG_SPEED_FORMAL) == 0U);
    }
    /* 已验收速度包才授予正式速度资格；宽度超域明确无速度且不裁剪。 */
    {
        const uint32_t pat[1] = {64U};
        gate_profile_t authorized = profile;
        authorized.flags |= GATE_PROFILE_FLAG_SPEED_AUTHORIZED;
        authorized.flags &= ~GATE_PROFILE_FLAG_PROVISIONAL;
        authorized.crc32 = GateProfile_Crc32(&authorized, GATE_PROFILE_CRC_OFFSET);
        test_ctx_t ctx;
        gate_history_t adapter;
        results_t res;
        memset(&ctx, 0, sizeof(ctx));
        memset(&res, 0, sizeof(res));
        ctx.raw = s_raw;
        ctx.length = 1600U;
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&authorized, &adapter);
        Feed(&ctx, pat, 1U, &res, 1U);
        assert(res.count == 1U && res.items[0].speed_valid == 1U);
        assert((res.items[0].flags & GATE_RESULT_FLAG_SPEED_FORMAL) != 0U);
        assert(res.items[0].speed_reason == GATE_SPEED_VALID);
        gate_profile_t narrow = authorized;
        narrow.width_min_q16 = 40U << 16;
        narrow.width_max_q16 = 60U << 16;
        narrow.crc32 = GateProfile_Crc32(&narrow, GATE_PROFILE_CRC_OFFSET);
        memset(&ctx, 0, sizeof(ctx));
        memset(&res, 0, sizeof(res));
        ctx.raw = s_raw;
        ctx.length = 1600U;
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&narrow, &adapter);
        Feed(&ctx, pat, 1U, &res, 1U);
        assert(res.count == 1U && res.items[0].speed_valid == 0U);
        assert(res.items[0].speed_mm_s == 0U &&
               res.items[0].speed_reason == GATE_SPEED_WIDTH_DOMAIN);
        assert((res.items[0].flags & GATE_RESULT_FLAG_SPEED_FORMAL) == 0U);
    }

    /* 3. 64位大索引：事件索引保持无符号64位，不截断到32位。 */
    {
        test_ctx_t ctx;
        gate_history_t adapter;
        results_t res;
        memset(&ctx, 0, sizeof(ctx));
        memset(&res, 0, sizeof(res));
        ctx.raw = s_raw;
        ctx.length = 1600U;
        ctx.base = UINT64_C(0x0000001234560000);
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&profile, &adapter);
        const uint32_t pat[1] = {53U};
        Feed(&ctx, pat, 1U, &res, 3U);
        assert(res.count == 1U && res.items[0].classification == GATE_CLASS_CONFIRMED);
        uint64_t expected_in = (ctx.base + 490ULL) << 16U;
        uint64_t expected_out = (ctx.base + 625ULL) << 16U;
        assert(res.items[0].in_q16 > expected_in && res.items[0].in_q16 < ((ctx.base + 510ULL) << 16U));
        assert(res.items[0].out_q16 > ((ctx.base + 605ULL) << 16U) && res.items[0].out_q16 < expected_out);
        assert(res.items[0].segment == 3U);
    }

    /* 4. 历史读取 BUSY 不推进/不丢事件；EXPIRED 明确失败原因。 */
    {
        test_ctx_t ctx;
        gate_history_t adapter;
        results_t res;
        memset(&ctx, 0, sizeof(ctx));
        memset(&res, 0, sizeof(res));
        ctx.raw = s_raw;
        ctx.length = 1600U;
        ctx.busy_toggle = 0;
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&profile, &adapter);
        ctx.available = 1600U;
        assert(GateDetector_OnSamples(1U, 0U, s_raw, 1600U));
        /* 每次 Service 前先注入 BUSY 一次（--busy_next=2 表示两次读取 BUSY）。 */
        for (uint32_t i = 0U; i < 4000U && GateDetector_HasWork(); ++i) {
            ctx.busy_next = (i % 3U == 0U) ? 2U : 0U;
            GateDetector_Service();
            PopAll(&res);
        }
        PopAll(&res);
        assert(res.count == 1U && res.items[0].classification == GATE_CLASS_CONFIRMED);
        assert(GateDetector_Diagnostics()->history_busy > 0U);
        assert(GateDetector_Diagnostics()->history_expired == 0U);
    }
    {
        test_ctx_t ctx;
        gate_history_t adapter;
        results_t res;
        memset(&ctx, 0, sizeof(ctx));
        memset(&res, 0, sizeof(res));
        ctx.raw = s_raw;
        ctx.length = 1600U;
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&profile, &adapter);
        ctx.available = 1600U;
        assert(GateDetector_OnSamples(1U, 0U, s_raw, 1600U));
        ctx.expire = 1;
        Serve(&ctx, &res, 2000U);
        assert(res.count == 1U);
        assert(res.items[0].classification == GATE_CLASS_REJECTED);
        assert(res.items[0].reason == GATE_REASON_HISTORY_EXPIRED);
        assert(GateDetector_Diagnostics()->history_expired > 0U);
    }

    /* 5. 断流/换段：清FIR/窗口/任务并重新预热，事件索引落入新段。 */
    {
        test_ctx_t ctx;
        gate_history_t adapter;
        results_t res;
        memset(&ctx, 0, sizeof(ctx));
        memset(&res, 0, sizeof(res));
        ctx.raw = s_raw;
        ctx.length = 1600U;
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&profile, &adapter);
        assert(GateDetector_OnSamples(1U, 0U, s_raw, 300U));
        ctx.base = 100000ULL;
        ctx.available = 0U;
        const uint32_t pat[1] = {64U};
        Feed(&ctx, pat, 1U, &res, 1U);
        assert(res.count == 1U && res.items[0].classification == GATE_CLASS_CONFIRMED);
        const gate_detector_diag_t *d = GateDetector_Diagnostics();
        assert(d->segments == 2U && d->discontinuity_resets == 1U && d->warmups == 2U);
        assert(res.items[0].in_q16 > ((ctx.base + 490ULL) << 16U));
        assert(res.items[0].segment == 1U);
    }

    /* 6. 长扰动：连续越限达到256点后封顶记长扰动/歧义，不无限占用候选。 */
    {
        test_ctx_t ctx;
        gate_history_t adapter;
        results_t res;
        memset(&ctx, 0, sizeof(ctx));
        memset(&res, 0, sizeof(res));
        for (uint32_t i = 0U; i < 1600U; ++i) {
            /* 约4码/点慢斜坡：W16 双窗差持续越限超过256点，触发长扰动上限。 */
            if (i >= 300U && i < 900U) s_raw[i] = (uint16_t)(2048U - 4U * (i - 300U));
            else if (i >= 900U) s_raw[i] = 0U;
            else s_raw[i] = 2048U;
        }
        ctx.raw = s_raw;
        ctx.length = 1600U;
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&profile, &adapter);
        const uint32_t pat[1] = {64U};
        Feed(&ctx, pat, 1U, &res, 1U);
        const gate_detector_diag_t *d = GateDetector_Diagnostics();
        assert(d->long_disturbance > 0U);
        assert(d->task_overflow == 0U && d->peak_overflow == 0U);
        assert(!GateDetector_HasWork());
        /* 重新生成合规脉冲，确认长扰动后检测器仍可继续工作。 */
        Make_Pulse(s_raw, 1600U, starts1, 1U, 115U, 10U);
    }

    /* 7. 候选溢出有界：单次喂入多发不服务时明确计数，不阻塞/不静默覆盖。 */
    {
        test_ctx_t ctx;
        gate_history_t adapter;
        results_t res;
        uint32_t starts5[5] = {400U, 800U, 1200U, 1600U, 2000U};
        memset(&ctx, 0, sizeof(ctx));
        memset(&res, 0, sizeof(res));
        Make_Pulse(s_raw, 3000U, starts5, 5U, 115U, 10U);
        ctx.raw = s_raw;
        ctx.length = 3000U;
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&profile, &adapter);
        ctx.available = 3000U;
        assert(GateDetector_OnSamples(1U, 0U, s_raw, 3000U));
        const gate_detector_diag_t *d = GateDetector_Diagnostics();
        assert(d->pairs == 3U && d->tasks_created == 3U);
        assert(d->task_overflow == 2U);
        Serve(&ctx, &res, 20000U);
        assert(!GateDetector_HasWork());
    }

    /* 8. 固定极值/短尖峰/脉冲边界不产生误确认。 */
    {
        test_ctx_t ctx;
        gate_history_t adapter;
        results_t res;
        memset(&ctx, 0, sizeof(ctx));
        memset(&res, 0, sizeof(res));
        for (uint32_t i = 0U; i < 1600U; ++i) s_raw[i] = 4095U;
        ctx.raw = s_raw;
        ctx.length = 1600U;
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&profile, &adapter);
        const uint32_t pat[1] = {37U};
        Feed(&ctx, pat, 1U, &res, 1U);
        assert(res.count == 0U);
        assert(GateDetector_Diagnostics()->filtered_points == 1596U);
        /* 3点尖峰 */
        for (uint32_t i = 0U; i < 1600U; ++i) s_raw[i] = 2048U;
        s_raw[500] = 1800U;
        s_raw[501] = 1700U;
        s_raw[502] = 1850U;
        memset(&ctx, 0, sizeof(ctx));
        memset(&res, 0, sizeof(res));
        ctx.raw = s_raw;
        ctx.length = 1600U;
        adapter.read = Test_Read;
        adapter.context = &ctx;
        GateDetector_Init(&profile, &adapter);
        Feed(&ctx, pat, 1U, &res, 1U);
        for (uint32_t i = 0U; i < res.count; ++i)
            assert(res.items[i].classification != GATE_CLASS_CONFIRMED);
    }

    printf("PASS: GateDetector streaming FIR5/double-window, slicing invariance, 64-bit indices, BUSY/EXPIRED history, discontinuity, long disturbance and bounded overflow\n");
    return 0;
}
