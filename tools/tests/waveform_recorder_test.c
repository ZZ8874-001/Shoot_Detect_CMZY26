/* WaveformRecorder 核心单元测试（无HAL）：
 * 索引/环回绕/确认点/正负事件/弱信号/慢变化/噪声/中止/冻结稳定性/CRC。
 * 确定性输入数组 + 独立参考CRC；不依赖设备或伪驱动。 */
#include "waveform_recorder.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define TEST_MAX_SAMPLES 40000U
#define TEST_TICK_BASE   1000ULL /* tick(index) = TEST_TICK_BASE + index */
#define TEST_BASE_CODE   2048U

static uint16_t s_data[TEST_MAX_SAMPLES];

static uint32_t Crc32Byte(uint32_t crc, uint8_t byte)
{
    uint32_t i;
    crc ^= (uint32_t)byte;
    for (i = 0U; i < 8U; ++i)
        crc = ((crc & 1U) != 0U) ? ((crc >> 1U) ^ 0xEDB88320UL) : (crc >> 1U);
    return crc;
}

static uint32_t Crc32Ref(const uint8_t *data, uint32_t length)
{
    uint32_t crc = 0xFFFFFFFFUL, i;
    for (i = 0U; i < length; ++i)
        crc = Crc32Byte(crc, data[i]);
    return crc ^ 0xFFFFFFFFUL;
}

/* CRC覆盖物理顺序前N个半字的小端字节序。 */
static uint32_t RingCrc(uint32_t points)
{
    uint32_t crc = 0xFFFFFFFFUL, i;
    for (i = 0U; i < points; ++i) {
        uint32_t value = g_waveform_ring[i];
        crc = Crc32Byte(crc, (uint8_t)(value & 0xFFU));
        crc = Crc32Byte(crc, (uint8_t)((value >> 8U) & 0xFFU));
    }
    return crc ^ 0xFFFFFFFFUL;
}

static void Fill(uint32_t start, uint32_t end, uint32_t value)
{
    uint32_t i;
    assert(end <= TEST_MAX_SAMPLES);
    for (i = start; i < end; ++i)
        s_data[i] = (uint16_t)value;
}

typedef struct {
    uint64_t next;
    uint32_t segment;
    uint32_t chunks;
} Feeder;

static void FeederInit(Feeder *f, uint32_t segment)
{
    f->next = 1U;
    f->segment = segment;
    f->chunks = 0U;
}

/* 按索引顺序分≤64点切片送入；返回是否仍在接收状态。 */
static void FeedUntil(Feeder *f, uint32_t end_index)
{
    while (f->next < end_index) {
        uint32_t first = (uint32_t)f->next;
        uint32_t count = end_index - first;
        waveform_state_t state = WaveformRecorder_State();
        if (state == WAVEFORM_STATE_ABORTED || state == WAVEFORM_STATE_FINALIZING ||
            state == WAVEFORM_STATE_READY)
            return;
        if (count > 64U)
            count = 64U;
        WaveformRecorder_AddSamples(first, f->segment, count, TEST_TICK_BASE + first, &s_data[first]);
        f->next += count;
        ++f->chunks;
    }
}

static uint32_t ServiceUntilReady(void)
{
    uint32_t calls = 0U;
    while (WaveformRecorder_State() == WAVEFORM_STATE_FINALIZING && calls < 1000U) {
        WaveformRecorder_Service();
        ++calls;
    }
    return calls;
}

static waveform_config_t Config(uint32_t post_ms, uint32_t rms_points, uint32_t confirm)
{
    waveform_config_t c;
    c.post_ms = post_ms;
    c.dc_shift = 12U;
    c.rms_points = rms_points;
    c.min_rms = 16U;
    c.noise_mult_q8 = 1024U;
    c.confirm_points = confirm;
    return c;
}

static void StartFresh(const waveform_config_t *config)
{
    WaveformRecorder_Init();
    assert(WaveformRecorder_State() == WAVEFORM_STATE_IDLE);
    assert(WaveformRecorder_Arm(config, 7U));
    assert(WaveformRecorder_State() == WAVEFORM_STATE_WARMUP);
}

/* 验证旋转后的时间顺序窗口与 g_data 期望一致（触发点k0、幅度delta、长度len）。 */
static void CheckWindow(const waveform_descriptor_t *d, uint32_t k0, int32_t delta, uint32_t len,
                        uint32_t base)
{
    uint32_t i;
    uint32_t n = d->points;
    assert(d->trigger_index == WAVEFORM_PRE_POINTS);
    assert(d->window_first == (uint64_t)k0 - WAVEFORM_PRE_POINTS);
    assert(d->trigger_abs == (uint64_t)k0);
    assert(d->first_tick == TEST_TICK_BASE + d->window_first);
    assert(d->oldest_offset == (uint32_t)(d->window_first % n));
    assert(d->crc32 == RingCrc(n));
    for (i = 0U; i < n; ++i) {
        uint64_t index = d->window_first + i;
        uint32_t expected = (index >= k0 && index < (uint64_t)k0 + len)
                                ? (uint32_t)((int32_t)base + delta) : base;
        uint32_t actual = g_waveform_ring[(d->oldest_offset + i) % n];
        if (actual != expected) {
            fprintf(stderr, "window mismatch i=%u index=%llu expected=%u actual=%u\n", i,
                    (unsigned long long)index, expected, actual);
            assert(false);
        }
    }
}

static void TestCrcVector(void)
{
    static const uint8_t check[] = "123456789";
    assert(Crc32Ref(check, 9U) == 0xCBF43926UL); /* zlib.crc32 一致的标准向量 */
}

static void TestConfigValidation(void)
{
    waveform_config_t c = Config(15U, 16U, 2U);
    assert(WaveformRecorder_ConfigValid(&c));
    assert(!WaveformRecorder_ConfigValid(NULL));
    c.post_ms = 4U; assert(!WaveformRecorder_ConfigValid(&c)); c.post_ms = 61U; assert(!WaveformRecorder_ConfigValid(&c));
    c = Config(15U, 16U, 2U); c.dc_shift = 7U; assert(!WaveformRecorder_ConfigValid(&c));
    c.dc_shift = 17U; assert(!WaveformRecorder_ConfigValid(&c));
    c = Config(15U, 16U, 2U); c.rms_points = 5U; assert(!WaveformRecorder_ConfigValid(&c));
    c.rms_points = 32U; assert(!WaveformRecorder_ConfigValid(&c));
    c = Config(15U, 16U, 2U); c.min_rms = 0U; assert(!WaveformRecorder_ConfigValid(&c));
    c.min_rms = 2049U; assert(!WaveformRecorder_ConfigValid(&c));
    c = Config(15U, 16U, 2U); c.noise_mult_q8 = 255U; assert(!WaveformRecorder_ConfigValid(&c));
    c.noise_mult_q8 = 4097U; assert(!WaveformRecorder_ConfigValid(&c));
    c = Config(15U, 16U, 2U); c.confirm_points = 0U; assert(!WaveformRecorder_ConfigValid(&c));
    c.confirm_points = 17U; assert(!WaveformRecorder_ConfigValid(&c));
    c = Config(60U, 4U, 1U); c.min_rms = 1U; c.noise_mult_q8 = 256U; c.dc_shift = 8U;
    assert(WaveformRecorder_ConfigValid(&c));
    /* Arm 拒绝无效配置且保持IDLE；非IDLE时拒绝再ARM。 */
    WaveformRecorder_Init();
    c.post_ms = 61U;
    assert(!WaveformRecorder_Arm(&c, 1U));
    assert(WaveformRecorder_State() == WAVEFORM_STATE_IDLE);
    c = Config(15U, 16U, 2U);
    assert(WaveformRecorder_Arm(&c, 1U));
    assert(!WaveformRecorder_Arm(&c, 1U));
    assert(WaveformRecorder_State() == WAVEFORM_STATE_WARMUP);
}

/* F01: 后窗15/5/60 ms → 2000/1000/6500点，trigger_index恒500，端点无多/少一点。 */
static void TestWindowSizes(void)
{
    static const uint32_t post_ms_list[] = {15U, 5U, 60U};
    uint32_t idx;
    for (idx = 0U; idx < 3U; ++idx) {
        waveform_config_t c = Config(post_ms_list[idx], 16U, 2U);
        waveform_descriptor_t d;
        Feeder f;
        uint32_t k0 = 20000U;
        uint32_t p = c.post_ms * 100U, n = 500U + p;
        uint32_t calls;
        Fill(0U, TEST_MAX_SAMPLES, TEST_BASE_CODE);
        Fill(k0, k0 + 30U, TEST_BASE_CODE + 200U);
        StartFresh(&c);
        FeederInit(&f, 7U);
        FeedUntil(&f, k0 + p); /* 最后送入 k0+P-1 */
        calls = ServiceUntilReady();
        assert(WaveformRecorder_State() == WAVEFORM_STATE_READY);
        assert(calls == (n + 127U) / 128U); /* 每轮Service至多128半字 */
        WaveformRecorder_GetDescriptor(&d);
        assert(d.points == n);
        assert(d.post_points == p);
        assert(d.config.post_ms == c.post_ms && d.config.rms_points == 16U);
        assert(d.min_code == TEST_BASE_CODE && d.max_code == TEST_BASE_CODE + 200U);
        assert(d.dc_q16 == ((uint32_t)TEST_BASE_CODE << 16));
        assert(d.noise_rms_q8 == 0U);
        assert(d.threshold_q8 == 16U << 8);
        CheckWindow(&d, k0, 200U, 30U, TEST_BASE_CODE);
        assert(WaveformRecorder_Release());
        assert(WaveformRecorder_State() == WAVEFORM_STATE_IDLE);
    }
}

/* F03: 多次物理环回绕、触发靠环尾；旋转后逐点等于输入，CRC口径一致。 */
static void TestRingWrapNearTail(void)
{
    struct { uint32_t post_ms, k0; } cases[] = {
        {15U, 500U + 4U * 2000U + 1990U}, /* oldest_offset=1990，靠环尾 */
        {60U, 500U + 1U * 6500U + 6490U}, /* oldest_offset=6490 */
    };
    uint32_t idx;
    for (idx = 0U; idx < 2U; ++idx) {
        waveform_config_t c = Config(cases[idx].post_ms, 8U, 1U);
        waveform_descriptor_t d;
        Feeder f;
        uint32_t p = c.post_ms * 100U, n = 500U + p;
        uint32_t k0 = cases[idx].k0;
        Fill(0U, TEST_MAX_SAMPLES, 3000U);
        Fill(k0, k0 + 12U, 2600U);
        StartFresh(&c);
        FeederInit(&f, 7U);
        FeedUntil(&f, k0 + p);
        assert(ServiceUntilReady() > 0U);
        assert(WaveformRecorder_State() == WAVEFORM_STATE_READY);
        WaveformRecorder_GetDescriptor(&d);
        assert(d.points == n);
        assert(d.oldest_offset == (uint32_t)(((uint64_t)k0 - 500U) % n));
        assert(d.oldest_offset > n - 20U || d.oldest_offset == 1990U || d.oldest_offset == 6490U);
        CheckWindow(&d, k0, -400, 12U, 3000U); /* delta为负：正负响应一致 */
        assert(d.min_code == 2600U && d.max_code == 3000U);
        assert(WaveformRecorder_Release());
    }
}

/* F02: 第1/2/16个连续越限点确认，k仍为首个越限点，后窗从k算。 */
static void TestConfirmPoints(void)
{
    static const uint32_t confirm_list[] = {1U, 2U, 16U};
    uint32_t idx;
    for (idx = 0U; idx < 3U; ++idx) {
        waveform_config_t c = Config(5U, 4U, confirm_list[idx]);
        waveform_descriptor_t d;
        Feeder f;
        uint32_t k0 = 11000U;
        uint32_t p = 500U;
        Fill(0U, TEST_MAX_SAMPLES, TEST_BASE_CODE);
        Fill(k0, k0 + 30U, TEST_BASE_CODE + 100U); /* rms=4,T=16: 首样本即越限 */
        StartFresh(&c);
        FeederInit(&f, 7U);
        FeedUntil(&f, k0 + p);
        assert(ServiceUntilReady() > 0U);
        WaveformRecorder_GetDescriptor(&d);
        assert(d.trigger_abs == (uint64_t)k0); /* 不是确认点k+C-1 */
        assert(d.config.confirm_points == confirm_list[idx]);
        CheckWindow(&d, k0, 100U, 30U, TEST_BASE_CODE);
        assert(WaveformRecorder_Release());
    }
}

/* 单个尖峰小于confirm_points时不触发，候选清除并恢复DC跟踪。 */
static void TestCandidateFallback(void)
{
    waveform_config_t c = Config(5U, 4U, 16U);
    Feeder f;
    uint32_t k0 = 10500U;
    Fill(0U, TEST_MAX_SAMPLES, TEST_BASE_CODE);
    Fill(k0, k0 + 1U, TEST_BASE_CODE + 500U); /* 单点尖峰：越限只持续4个样本 */
    StartFresh(&c);
    FeederInit(&f, 7U);
    FeedUntil(&f, k0 + 400U);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_ARMED);
    assert(WaveformRecorder_Reason() == WAVEFORM_REASON_NONE);
    assert(WaveformRecorder_SampleCount() == k0 + 400U - 1U);
    /* 之后持续的小幅变化不应因候选残留而触发。 */
    Fill(k0 + 400U, k0 + 900U, TEST_BASE_CODE + 8U);
    FeedUntil(&f, k0 + 900U);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_ARMED);
    WaveformRecorder_Abort(WAVEFORM_REASON_CANCELLED);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_ABORTED);
    assert(WaveformRecorder_Release());
}

/* F04: 预热不足、RMS未填满不进入ARMED；不伪造前窗或上次历史。 */
static void TestNotArmedBeforeHistory(void)
{
    waveform_config_t c = Config(15U, 16U, 2U);
    Feeder f;
    Fill(0U, TEST_MAX_SAMPLES, TEST_BASE_CODE);
    /* 预热中即使出现大阶跃也不触发。 */
    Fill(5000U, 5030U, TEST_BASE_CODE + 500U);
    StartFresh(&c);
    FeederInit(&f, 7U);
    FeedUntil(&f, 10000U); /* 送入索引1..9999，共9999点 */
    assert(WaveformRecorder_State() == WAVEFORM_STATE_WARMUP);
    assert(WaveformRecorder_ProgressWarmup() == 9999U);
    FeedUntil(&f, 10001U); /* 索引10000：预热完成，RMS尚未填 */
    assert(WaveformRecorder_State() == WAVEFORM_STATE_WARMUP);
    assert(WaveformRecorder_ProgressWarmup() == WAVEFORM_WARMUP_POINTS);
    FeedUntil(&f, 10016U); /* 索引10001..10015 共15个残差 */
    assert(WaveformRecorder_State() == WAVEFORM_STATE_WARMUP);
    FeedUntil(&f, 10017U); /* 索引10016：短RMS窗填满 */
    assert(WaveformRecorder_State() == WAVEFORM_STATE_ARMED);
    assert(WaveformRecorder_ProgressPost() == 0U);
    /* 重新ARM会清空旧的DC/噪声/候选：用不同基线再次验证阈值来自本次预热。 */
    WaveformRecorder_Abort(WAVEFORM_REASON_CANCELLED);
    assert(WaveformRecorder_Release());
    Fill(0U, TEST_MAX_SAMPLES, 2400U);
    Fill(11000U, 11030U, 2600U);
    StartFresh(&c);
    FeederInit(&f, 7U);
    FeedUntil(&f, 11000U + 1500U); /* P=1500 */
    assert(ServiceUntilReady() > 0U);
    {
        waveform_descriptor_t d;
        WaveformRecorder_GetDescriptor(&d);
        assert(d.dc_q16 == (2400U << 16));
        assert(d.trigger_abs == 11000U);
    }
    assert(WaveformRecorder_Release());
}

/* F05: 正负事件、弱信号、边界、慢变化与噪声门限。 */
static void TestSignalClasses(void)
{
    waveform_config_t c = Config(5U, 4U, 1U);
    Feeder f;
    waveform_descriptor_t d;
    uint32_t k0 = 10500U;

    /* 正/负事件对称触发。 */
    static const int32_t deltas[] = {200, -200};
    uint32_t s;
    for (s = 0U; s < 2U; ++s) {
        Fill(0U, TEST_MAX_SAMPLES, TEST_BASE_CODE);
        Fill(k0, k0 + 40U, (uint32_t)((int32_t)TEST_BASE_CODE + deltas[s]));
        StartFresh(&c);
        FeederInit(&f, 7U);
        FeedUntil(&f, k0 + 500U);
        assert(ServiceUntilReady() > 0U);
        WaveformRecorder_GetDescriptor(&d);
        assert(d.trigger_abs == k0);
        CheckWindow(&d, k0, deltas[s], 40U, TEST_BASE_CODE);
        assert(WaveformRecorder_Release());
    }

    /* 门限边界：rms=4, T=16 → 残差RMS须严格大于16；等值不越限。 */
    c = Config(5U, 4U, 1U);
    Fill(0U, TEST_MAX_SAMPLES, TEST_BASE_CODE);
    Fill(k0, k0 + 200U, TEST_BASE_CODE + 16U);
    StartFresh(&c);
    FeederInit(&f, 7U);
    FeedUntil(&f, k0 + 300U);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_ARMED); /* 16码持续不越限 */
    Fill(k0 + 300U, k0 + 500U, TEST_BASE_CODE + 17U);
    FeedUntil(&f, k0 + 500U);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_POST); /* 17码首样本即越限 */
    assert(WaveformRecorder_Reason() == WAVEFORM_REASON_NONE);
    WaveformRecorder_Abort(WAVEFORM_REASON_CANCELLED);
    assert(WaveformRecorder_Release());

    /* 慢变化：0.016码/样本斜坡，DC跟踪，不触发。 */
    {
        uint32_t i;
        for (i = 0U; i < TEST_MAX_SAMPLES; ++i)
            s_data[i] = (uint16_t)(TEST_BASE_CODE + (i / 1024U)); /* 约0.001码/样本 */
        StartFresh(&c);
        FeederInit(&f, 7U);
        FeedUntil(&f, 12000U);
        assert(WaveformRecorder_State() == WAVEFORM_STATE_ARMED);
    }

    /* 噪声基线：确定性伪随机 ±6；+100阶跃触发，+8阶跃不触发。 */
    {
        uint32_t i, seed = 0x1234567U;
        for (i = 0U; i < TEST_MAX_SAMPLES; ++i) {
            seed = seed * 1103515245U + 12345U;
            s_data[i] = (uint16_t)(TEST_BASE_CODE + (int32_t)((seed >> 16U) % 13U) - 6);
        }
        for (i = k0; i < k0 + 40U; ++i)
            s_data[i] = (uint16_t)(TEST_BASE_CODE + 100 + (int32_t)((s_data[i] - TEST_BASE_CODE) / 2));
        c = Config(5U, 16U, 2U); /* n=16, T=16: 100²/16>256 首样本越限 */
        StartFresh(&c);
        FeederInit(&f, 7U);
        FeedUntil(&f, k0 + 500U);
        assert(ServiceUntilReady() > 0U);
        WaveformRecorder_GetDescriptor(&d);
        assert(d.trigger_abs == k0);
        assert(d.noise_rms_q8 >= (2U << 8) && d.noise_rms_q8 <= (5U << 8)); /* 均匀±6的RMS约3.5码 */
        assert(d.threshold_q8 >= (16U << 8)); /* max(最小门限, 噪声×倍率) */
        assert(WaveformRecorder_Release());

        /* 弱信号(+8)不触发。 */
        for (i = 0U; i < TEST_MAX_SAMPLES; ++i) {
            seed = seed * 1103515245U + 12345U;
            s_data[i] = (uint16_t)(TEST_BASE_CODE + (int32_t)((seed >> 16U) % 13U) - 6);
        }
        for (i = k0; i < k0 + 200U; ++i)
            s_data[i] = (uint16_t)(TEST_BASE_CODE + 8U);
        StartFresh(&c);
        FeederInit(&f, 7U);
        FeedUntil(&f, k0 + 400U);
        assert(WaveformRecorder_State() == WAVEFORM_STATE_ARMED);
        WaveformRecorder_Abort(WAVEFORM_REASON_CANCELLED);
        assert(WaveformRecorder_Release());
    }
}

/* F06(核心): 序号缺口/重复、段变化、非法码、FINALIZING/READY不受理取消、原因保留。 */
static void TestAbortRules(void)
{
    waveform_config_t c = Config(5U, 4U, 1U);
    Feeder f;
    Fill(0U, TEST_MAX_SAMPLES, TEST_BASE_CODE);
    Fill(11000U, 11030U, TEST_BASE_CODE + 100U);

    /* 序号缺口。 */
    StartFresh(&c);
    FeederInit(&f, 7U);
    FeedUntil(&f, 200U);
    {
        uint32_t before = WaveformRecorder_SampleCount();
        uint16_t sample = TEST_BASE_CODE;
        WaveformRecorder_AddSamples(205U, 7U, 1U, TEST_TICK_BASE + 205U, &sample); /* 期望201 */
        assert(WaveformRecorder_State() == WAVEFORM_STATE_ABORTED);
        assert(WaveformRecorder_Reason() == WAVEFORM_REASON_SEQUENCE);
        assert(WaveformRecorder_SampleCount() == before); /* 保留已收点数，不把缺片计入 */
        WaveformRecorder_Abort(WAVEFORM_REASON_CANCELLED); /* 不改写首个原因 */
        assert(WaveformRecorder_Reason() == WAVEFORM_REASON_SEQUENCE);
        assert(WaveformRecorder_Release());
        assert(WaveformRecorder_State() == WAVEFORM_STATE_IDLE);
        assert(WaveformRecorder_Reason() == WAVEFORM_REASON_NONE);
    }

    /* 重复序号。 */
    StartFresh(&c);
    FeederInit(&f, 7U);
    FeedUntil(&f, 100U);
    {
        uint32_t repeated = 99U;
        WaveformRecorder_AddSamples(repeated, 7U, 1U, TEST_TICK_BASE + repeated, &s_data[repeated]);
        assert(WaveformRecorder_State() == WAVEFORM_STATE_ABORTED);
        assert(WaveformRecorder_Reason() == WAVEFORM_REASON_SEQUENCE);
        assert(WaveformRecorder_Release());
    }

    /* 采样段变化。 */
    StartFresh(&c);
    FeederInit(&f, 7U);
    FeedUntil(&f, 100U);
    {
        uint16_t sample = TEST_BASE_CODE;
        WaveformRecorder_AddSamples(100U, 8U, 1U, TEST_TICK_BASE + 100U, &sample);
        assert(WaveformRecorder_State() == WAVEFORM_STATE_ABORTED);
        assert(WaveformRecorder_Reason() == WAVEFORM_REASON_SEGMENT);
        assert(WaveformRecorder_Release());
    }

    /* 超范围原始码。 */
    StartFresh(&c);
    FeederInit(&f, 7U);
    FeedUntil(&f, 100U);
    {
        uint16_t bad = 4096U;
        WaveformRecorder_AddSamples(100U, 7U, 1U, TEST_TICK_BASE + 100U, &bad);
        assert(WaveformRecorder_State() == WAVEFORM_STATE_ABORTED);
        assert(WaveformRecorder_Reason() == WAVEFORM_REASON_INTERNAL);
        assert(WaveformRecorder_Release());
    }

    /* POST可中止；FINALIZING/READY忽略取消并保留数据。 */
    c = Config(60U, 4U, 1U); /* P=6000，便于停在POST */
    StartFresh(&c);
    FeederInit(&f, 7U);
    FeedUntil(&f, 11001U); /* 触发样本11000 */
    assert(WaveformRecorder_State() == WAVEFORM_STATE_POST);
    assert(WaveformRecorder_ProgressPost() == 1U);
    WaveformRecorder_Abort(WAVEFORM_REASON_CANCELLED);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_ABORTED);
    assert(WaveformRecorder_Reason() == WAVEFORM_REASON_CANCELLED);
    assert(WaveformRecorder_Release());

    StartFresh(&c);
    FeederInit(&f, 7U);
    FeedUntil(&f, 11000U + 6000U);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_FINALIZING);
    WaveformRecorder_Abort(WAVEFORM_REASON_CANCELLED);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_FINALIZING);
    assert(WaveformRecorder_Reason() == WAVEFORM_REASON_NONE);
    assert(ServiceUntilReady() > 0U);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_READY);
    WaveformRecorder_Abort(WAVEFORM_REASON_SEQUENCE);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_READY);
    assert(WaveformRecorder_Reason() == WAVEFORM_REASON_NONE);
    assert(WaveformRecorder_Release());
}

/* F07(核心): READY后继续送入样本/Service/Abort不改变冻结波形与描述符。 */
static void TestFrozenStability(void)
{
    waveform_config_t c = Config(5U, 4U, 2U);
    waveform_descriptor_t d0, d1;
    Feeder f;
    uint32_t k0 = 11000U;
    uint32_t i;
    uint16_t snapshot[1000];
    Fill(0U, TEST_MAX_SAMPLES, TEST_BASE_CODE);
    Fill(k0, k0 + 25U, TEST_BASE_CODE + 150U);
    StartFresh(&c);
    FeederInit(&f, 7U);
    FeedUntil(&f, k0 + 500U);
    assert(ServiceUntilReady() > 0U);
    WaveformRecorder_GetDescriptor(&d0);
    for (i = 0U; i < 1000U; ++i)
        snapshot[i] = g_waveform_ring[i];
    for (i = 0U; i < 50U; ++i) {
        uint16_t sample = 100U;
        WaveformRecorder_AddSamples(30000U + i, 2U, 1U, TEST_TICK_BASE + 30000U + i, &sample);
        WaveformRecorder_Service();
        WaveformRecorder_Abort(WAVEFORM_REASON_STREAM_ERROR);
    }
    assert(WaveformRecorder_State() == WAVEFORM_STATE_READY);
    WaveformRecorder_GetDescriptor(&d1);
    assert(memcmp(&d0, &d1, sizeof(d0)) == 0);
    assert(memcmp(snapshot, (const void *)g_waveform_ring, sizeof(snapshot)) == 0);
    assert(d0.trigger_abs == k0);
    assert(WaveformRecorder_Release());
}

int main(void)
{
    TestCrcVector();
    TestConfigValidation();
    TestWindowSizes();
    TestRingWrapNearTail();
    TestConfirmPoints();
    TestCandidateFallback();
    TestNotArmedBeforeHistory();
    TestSignalClasses();
    TestAbortRules();
    TestFrozenStability();
    puts("PASS: waveform recorder core (windows, wrap, confirm, signals, aborts, freeze, CRC)");
    return 0;
}
