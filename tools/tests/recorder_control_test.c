/* RecorderControl 共享RAM协议测试：身份/布局表、请求CRC与握手、重复/冲突、
 * 资格位、取消范围、连续性中止、冻结描述符发布序号、READY数据不被改写、释放匹配。
 * 使用合成样本；不依赖设备、HAL或真实ADC。 */
#include "recorder_control.h"
#include "waveform_recorder.h"
#include "main_app.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* main_app.c 提供的只读字符串/UID在测试中的替身。 */
const char g_firmware_version[] = "test-ver";
const char g_firmware_build[] = "test-build";
void Board_McuUid(uint32_t uid[3])
{
    uid[0] = 0x11223344U;
    uid[1] = 0x55667788U;
    uid[2] = 0x99AABBCCU;
}

#define TEST_TICK_BASE 500000ULL
#define TEST_SAMPLES   40001U
static uint16_t g_samples[TEST_SAMPLES];
static uint64_t g_next_sample;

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
    assert(end <= TEST_SAMPLES);
    for (i = start; i < end; ++i)
        g_samples[i] = (uint16_t)value;
}

typedef struct {
    uint32_t opcode;
    uint64_t nonce;
    uint32_t capture_id;
    waveform_config_t cfg;
    uint32_t cancel_scope;
} Request;

static waveform_config_t DefaultConfig(void)
{
    waveform_config_t c;
    c.post_ms = 15U;
    c.dc_shift = 12U;
    c.rms_points = 16U;
    c.min_rms = 16U;
    c.noise_mult_q8 = 1024U;
    c.confirm_points = 2U;
    return c;
}

static recorder_context_t DefaultContext(void)
{
    recorder_context_t c;
    c.now_ms = 1000U;
    c.qualification = RECORDER_QUAL_REQUIRED;
    c.segment = 9U;
    c.config_generation = 10U;
    c.power_generation = 20U;
    c.adc_generation = 30U;
    c.overruns = 0U;
    c.dma_errors = 0U;
    c.clock_errors = 0U;
    c.read_dropped = 0U;
    c.read_overwritten = 0U;
    c.vdda_mv = 3300U;
    c.reference_mv = 1650U;
    return c;
}

static void ResetAll(void)
{
    WaveformRecorder_Init();
    RecorderControl_Init();
    g_next_sample = 1U;
    memset(g_samples, 0, sizeof(g_samples));
}

static uint32_t HostRequestCrc(uint32_t seq, const Request *r)
{
    uint8_t buf[64];
    uint32_t n = 0U, i;
    uint32_t values[16];
    values[0] = seq;
    values[1] = r->opcode;
    values[2] = (uint32_t)(r->nonce & 0xFFFFFFFFULL);
    values[3] = (uint32_t)(r->nonce >> 32);
    values[4] = r->capture_id;
    values[5] = r->cfg.post_ms;
    values[6] = r->cfg.dc_shift;
    values[7] = r->cfg.rms_points;
    values[8] = r->cfg.min_rms;
    values[9] = r->cfg.noise_mult_q8;
    values[10] = r->cfg.confirm_points;
    values[11] = r->cancel_scope;
    values[12] = values[13] = values[14] = values[15] = 0U; /* request_reserved写0并参与CRC */
    for (i = 0U; i < 16U; ++i) {
        buf[n++] = (uint8_t)(values[i] & 0xFFU);
        buf[n++] = (uint8_t)((values[i] >> 8U) & 0xFFU);
        buf[n++] = (uint8_t)((values[i] >> 16U) & 0xFFU);
        buf[n++] = (uint8_t)((values[i] >> 24U) & 0xFFU);
    }
    return Crc32Ref(buf, n);
}

/* 与固件相同口径：从共享结构按规范化小端读出 [request_seq, request_crc)。 */
static uint32_t StructRequestCrc(void)
{
    const volatile uint8_t *base = (const volatile uint8_t *)&s_recorder;
    uint32_t crc = 0xFFFFFFFFUL, off;
    for (off = (uint32_t)offsetof(recorder_shared_t, request_seq);
         off < (uint32_t)offsetof(recorder_shared_t, request_crc); ++off)
        crc = Crc32Byte(crc, base[off]);
    return crc ^ 0xFFFFFFFFUL;
}

static void WriteRequest(uint32_t seq, const Request *r, bool commit)
{
    uint32_t i;
    s_recorder.request_seq = seq;
    s_recorder.opcode = r->opcode;
    s_recorder.nonce_lo = (uint32_t)(r->nonce & 0xFFFFFFFFULL);
    s_recorder.nonce_hi = (uint32_t)(r->nonce >> 32);
    s_recorder.capture_id = r->capture_id;
    s_recorder.post_ms = r->cfg.post_ms;
    s_recorder.dc_shift = r->cfg.dc_shift;
    s_recorder.rms_points = r->cfg.rms_points;
    s_recorder.min_rms = r->cfg.min_rms;
    s_recorder.noise_mult_q8 = r->cfg.noise_mult_q8;
    s_recorder.confirm_points = r->cfg.confirm_points;
    s_recorder.cancel_scope = r->cancel_scope;
    for (i = 0U; i < RECORDER_REQUEST_RESERVED_BYTES; ++i)
        s_recorder.request_reserved[i] = 0U;
    s_recorder.request_crc = HostRequestCrc(seq, r);
    if (commit)
        s_recorder.command = seq;
}

static uint32_t Send(recorder_context_t *ctx, uint32_t seq, const Request *r)
{
    WriteRequest(seq, r, true);
    RecorderControl_Service(ctx);
    assert(s_recorder.ack_seq == seq);
    return s_recorder.result;
}

static Request ArmRequest(uint64_t nonce, const waveform_config_t *cfg)
{
    Request r;
    memset(&r, 0, sizeof(r));
    r.opcode = (uint32_t)RECORDER_OPCODE_ARM;
    r.nonce = nonce;
    r.cfg = *cfg;
    return r;
}

static Request CancelRequest(uint64_t nonce, uint32_t capture_id, uint32_t scope)
{
    Request r;
    memset(&r, 0, sizeof(r));
    r.opcode = (uint32_t)RECORDER_OPCODE_CANCEL;
    r.nonce = nonce;
    r.capture_id = capture_id;
    r.cancel_scope = scope;
    return r;
}

static Request ReleaseRequest(uint64_t nonce, uint32_t capture_id)
{
    Request r;
    memset(&r, 0, sizeof(r));
    r.opcode = (uint32_t)RECORDER_OPCODE_RELEASE;
    r.nonce = nonce;
    r.capture_id = capture_id;
    return r;
}

static void FeedTo(uint64_t end_index, uint32_t segment)
{
    while (g_next_sample < end_index) {
        waveform_state_t st = WaveformRecorder_State();
        uint64_t first = g_next_sample;
        uint32_t count;
        if (st == WAVEFORM_STATE_ABORTED || st == WAVEFORM_STATE_FINALIZING ||
            st == WAVEFORM_STATE_READY)
            return;
        count = (end_index - first) > 64U ? 64U : (uint32_t)(end_index - first);
        WaveformRecorder_AddSamples(first, segment, count, TEST_TICK_BASE + first, &g_samples[first]);
        g_next_sample = first + count;
    }
}

/* 驱动到READY：step在k0处幅度delta、长度len；post_ms=15、rms=16、confirm=2时
 * 首步样本即越限并立即确认，k=k0。返回期间Service调用次数。 */
static uint32_t RunToReady(uint64_t nonce, uint32_t *capture_id)
{
    waveform_config_t cfg = DefaultConfig();
    recorder_context_t ctx = DefaultContext();
    Request arm = ArmRequest(nonce, &cfg);
    uint32_t p = cfg.post_ms * 100U, calls = 0U;
    assert(Send(&ctx, 1U, &arm) == (uint32_t)BOARD_OK);
    *capture_id = s_recorder.current_capture_id;
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
    g_next_sample = 1U;
    Fill(0U, TEST_SAMPLES, 2048U);
    Fill(11000U, 11030U, 2248U);
    FeedTo(11000U + p, ctx.segment);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_FINALIZING);
    while (WaveformRecorder_State() == WAVEFORM_STATE_FINALIZING && calls < 200U) {
        RecorderControl_Service(&ctx);
        ++calls;
    }
    assert(WaveformRecorder_State() == WAVEFORM_STATE_READY);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
    return calls;
}

static void CheckOrderedWindow(uint32_t k0, uint32_t delta, uint32_t len)
{
    uint32_t i, n = s_recorder.f_points;
    uint64_t window_first = ((uint64_t)s_recorder.f_window_first_hi << 32) | s_recorder.f_window_first_lo;
    for (i = 0U; i < n; ++i) {
        uint64_t index = window_first + i;
        uint32_t expected = (index >= k0 && index < (uint64_t)k0 + len) ? 2048U + delta : 2048U;
        uint32_t actual = g_waveform_ring[(s_recorder.f_oldest_offset + i) % n];
        assert(actual == expected);
    }
}

static void TestInitAndLayout(void)
{
    static const char *names[] = {
        "magic", "abi", "struct_size", "ring_capacity", "ring_address",
        "firmware_version", "firmware_build", "mcu_uid",
        "command", "request_seq", "opcode", "nonce_lo", "nonce_hi", "capture_id",
        "post_ms", "dc_shift", "rms_points", "min_rms", "noise_mult_q8",
        "confirm_points", "cancel_scope", "request_reserved", "request_crc",
        "ack_seq", "result", "state", "reason", "heartbeat",
        "current_nonce_lo", "current_nonce_hi", "current_capture_id",
        "progress_warmup", "progress_post", "qualification", "sample_count", "status_reserved",
        "freeze_publish_seq", "f_nonce_lo", "f_nonce_hi", "f_capture_id", "f_segment",
        "f_window_first_lo", "f_window_first_hi", "f_trigger_lo", "f_trigger_hi",
        "f_first_tick_lo", "f_first_tick_hi", "f_points", "f_oldest_offset",
        "f_trigger_index", "f_crc32", "f_vdda_mv", "f_reference_mv",
        "f_config_generation", "f_power_generation", "f_adc_generation",
        "f_sample_hz", "f_channel", "f_differential", "f_zero_code",
        "f_resolution_bits", "f_oversampling_ratio", "f_oversampling_shift",
        "f_sample_cycles_x10", "f_post_ms", "f_dc_shift", "f_rms_points",
        "f_min_rms", "f_noise_mult_q8", "f_confirm_points", "f_dc_q16",
        "f_noise_rms_q8", "f_threshold_q8", "f_min_code", "f_max_code",
        "f_overruns", "f_dma_errors", "f_clock_errors", "f_read_dropped",
        "f_read_overwritten", "freeze_reserved",
    };
    uint32_t i;
    ResetAll();
    assert(sizeof(recorder_shared_t) == 428U);
    assert(s_recorder.magic == RECORDER_MAGIC);
    assert(s_recorder.abi == RECORDER_ABI);
    assert(s_recorder.struct_size == 428U);
    assert(s_recorder.ring_capacity == 6500U);
    assert(s_recorder.ring_address == (uint32_t)(uintptr_t)g_waveform_ring);
    assert(strcmp((const char *)s_recorder.firmware_version, "test-ver") == 0);
    assert(strcmp((const char *)s_recorder.firmware_build, "test-build") == 0);
    assert(s_recorder.mcu_uid[0] == 0x44U && s_recorder.mcu_uid[3] == 0x11U);
    assert(s_recorder.mcu_uid[4] == 0x88U && s_recorder.mcu_uid[8] == 0xCCU && s_recorder.mcu_uid[11] == 0x99U);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    assert(s_recorder.command == 0U && s_recorder.ack_seq == 0U && s_recorder.freeze_publish_seq == 0U);
    assert(s_recorder.qualification == 0U && s_recorder.current_capture_id == 0U);
    for (i = 0U; i < RECORDER_STATUS_RESERVED_BYTES; ++i)
        assert(s_recorder.status_reserved[i] == 0U);
    for (i = 0U; i < RECORDER_FREEZE_RESERVED_BYTES; ++i)
        assert(s_recorder.freeze_reserved[i] == 0U);
    /* 精确偏移与清单生成器输出一致。 */
    assert(offsetof(recorder_shared_t, magic) == 0U);
    assert(offsetof(recorder_shared_t, firmware_version) == 20U);
    assert(offsetof(recorder_shared_t, mcu_uid) == 72U);
    assert(offsetof(recorder_shared_t, command) == 84U);
    assert(offsetof(recorder_shared_t, request_seq) == 88U);
    assert(offsetof(recorder_shared_t, request_crc) == 152U);
    assert(offsetof(recorder_shared_t, ack_seq) == 156U);
    assert(offsetof(recorder_shared_t, status_reserved) == 204U);
    assert(offsetof(recorder_shared_t, freeze_publish_seq) == 220U);
    assert(offsetof(recorder_shared_t, f_crc32) == 276U);
    assert(offsetof(recorder_shared_t, freeze_reserved) == 396U);
    assert(sizeof(recorder_shared_t) == 428U);
    /* 布局描述表逐项匹配。 */
    assert(g_recorder_layout.magic == RECORDER_LAYOUT_MAGIC);
    assert(g_recorder_layout.version == RECORDER_LAYOUT_VERSION);
    assert(g_recorder_layout.header_bytes == 24U);
    assert(g_recorder_layout.struct_size == 428U);
    assert(g_recorder_layout.ring_capacity == 6500U);
    assert(g_recorder_layout.field_count == 81U);
    assert(RecorderControl_LayoutFieldCount() == g_recorder_layout.field_count);
    assert(g_recorder_layout.field_count == sizeof(names) / sizeof(names[0]));
    for (i = 0U; i < g_recorder_layout.field_count; ++i) {
        const recorder_field_desc_t *f = &g_recorder_layout.fields[i];
        assert(strcmp(f->name, names[i]) == 0);
        if (i < 8U) assert(f->access == REC_ACCESS_IDENTITY);
        else if (i < 23U) assert(f->access == REC_ACCESS_REQUEST);
        else if (i < 36U) assert(f->access == REC_ACCESS_STATUS);
        else assert(f->access == REC_ACCESS_FREEZE);
    }
    assert(strcmp(g_recorder_layout.fields[5].name, "firmware_version") == 0);
    assert(g_recorder_layout.fields[5].offset == 20U && g_recorder_layout.fields[5].width == 28U);
    assert(g_recorder_layout.fields[80].offset == 396U && g_recorder_layout.fields[80].width == 32U);
}

static void TestRequestHandshake(void)
{
    recorder_context_t ctx = DefaultContext();
    waveform_config_t cfg = DefaultConfig();
    Request arm = ArmRequest(0x1122334455667788ULL, &cfg);
    ResetAll();
    /* 半请求1：字段+CRC已写但未提交command → 不执行。 */
    WriteRequest(1U, &arm, false);
    assert(s_recorder.request_crc == StructRequestCrc()); /* 主机/固件CRC口径一致 */
    RecorderControl_Service(&ctx);
    assert(s_recorder.ack_seq == 0U && s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_IDLE);
    /* 半请求2：command=1但CRC不符 → 不执行。 */
    s_recorder.request_crc ^= 1U;
    s_recorder.command = 1U;
    RecorderControl_Service(&ctx);
    assert(s_recorder.ack_seq == 0U && WaveformRecorder_State() == WAVEFORM_STATE_IDLE);
    /* 完整提交：修正CRC，command保持一致 → 执行。 */
    s_recorder.request_crc = HostRequestCrc(1U, &arm);
    RecorderControl_Service(&ctx);
    assert(s_recorder.ack_seq == 1U && s_recorder.result == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
    assert(s_recorder.current_capture_id == 1U);
    assert(s_recorder.current_nonce_lo == 0x55667788U && s_recorder.current_nonce_hi == 0x11223344U);
    assert(s_recorder.qualification == RECORDER_QUAL_REQUIRED);
    assert(s_recorder.heartbeat == ctx.now_ms);

    /* 相同请求重发（同内存内容，无新写入）：不重复ARM。 */
    ctx.now_ms = 1100U;
    RecorderControl_Service(&ctx);
    assert(s_recorder.ack_seq == 1U && s_recorder.result == (uint32_t)BOARD_OK);
    assert(s_recorder.current_capture_id == 1U && s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
    assert(s_recorder.heartbeat == 1100U);
    /* 主机逐字节重写完全相同的请求。 */
    WriteRequest(1U, &arm, true);
    RecorderControl_Service(&ctx);
    assert(s_recorder.ack_seq == 1U && s_recorder.result == (uint32_t)BOARD_OK);
    assert(s_recorder.current_capture_id == 1U);

    /* 同序号不同内容 → 冲突；不改状态、不覆盖原摘要。 */
    {
        Request changed = arm;
        changed.cfg.post_ms = 20U;
        WriteRequest(1U, &changed, true);
        RecorderControl_Service(&ctx);
        assert(s_recorder.ack_seq == 1U && s_recorder.result == (uint32_t)BOARD_CONFLICT);
        assert(s_recorder.current_capture_id == 1U && s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
        /* 再发原始请求：仍返回原应答（OK），不重复执行为BUSY等。 */
        WriteRequest(1U, &arm, true);
        RecorderControl_Service(&ctx);
        assert(s_recorder.ack_seq == 1U && s_recorder.result == (uint32_t)BOARD_OK);
        assert(s_recorder.current_capture_id == 1U && s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
    }

    /* 请求保留字段非零（CRC覆盖它）→ INVALID。 */
    {
        Request reserved_bad = arm;
        uint32_t i;
        WriteRequest(2U, &reserved_bad, false);
        s_recorder.request_reserved[0] = 1U;
        s_recorder.request_crc = StructRequestCrc(); /* CRC与含非零保留字段的内容一致 */
        s_recorder.command = 2U;
        RecorderControl_Service(&ctx);
        assert(s_recorder.ack_seq == 2U && s_recorder.result == (uint32_t)BOARD_INVALID);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
        for (i = 0U; i < RECORDER_REQUEST_RESERVED_BYTES; ++i)
            assert(s_recorder.request_reserved[i] == 0U || i == 0U);
        assert(s_recorder.request_reserved[0] == 1U); /* 固件从不改写请求组 */
    }
    /* 未知opcode → INVALID。 */
    {
        Request bad = arm;
        bad.opcode = 9U;
        assert(Send(&ctx, 3U, &bad) == (uint32_t)BOARD_INVALID);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
        assert(s_recorder.current_capture_id == 1U);
    }

    /* 新序号CANCEL + RELEASE 正常关闭；重复RELEASE只回原应答。 */
    {
        Request cancel = CancelRequest(arm.nonce, 1U, 0U);
        Request release = ReleaseRequest(arm.nonce, 1U);
        assert(Send(&ctx, 4U, &cancel) == (uint32_t)BOARD_OK);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ABORTED);
        assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_CANCELLED);
        assert(Send(&ctx, 5U, &release) == (uint32_t)BOARD_OK);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
        assert(s_recorder.current_capture_id == 0U && s_recorder.current_nonce_lo == 0U &&
               s_recorder.current_nonce_hi == 0U);
        WriteRequest(5U, &release, true);
        RecorderControl_Service(&ctx);
        assert(s_recorder.ack_seq == 5U && s_recorder.result == (uint32_t)BOARD_OK); /* 仅原应答 */
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
        /* 旧nonce/编号的RELEASE（新序号）→ EXPIRED。 */
        assert(Send(&ctx, 6U, &release) == (uint32_t)BOARD_EXPIRED);
    }
}

static void TestArmValidation(void)
{
    waveform_config_t cfg = DefaultConfig();
    Request arm = ArmRequest(0xABCDEF0123456789ULL, &cfg);
    recorder_context_t ctx;
    uint32_t bit;

    /* 每个资格位单独缺失都必须拒绝，且不生成录制编号、保持IDLE。 */
    for (bit = 0U; bit < 14U; ++bit) {
        ResetAll();
        ctx = DefaultContext();
        ctx.qualification = RECORDER_QUAL_REQUIRED & ~(1UL << bit);
        RecorderControl_Service(&ctx);
        assert(Send(&ctx, 1U, &arm) == (uint32_t)BOARD_NOT_READY);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
        assert(s_recorder.current_capture_id == 0U);
        assert(s_recorder.qualification == ctx.qualification);
        ctx.qualification = RECORDER_QUAL_REQUIRED;
        assert(Send(&ctx, 2U, &arm) == (uint32_t)BOARD_OK);
        assert(s_recorder.current_capture_id == 1U); /* 失败未消耗编号 */
    }

    /* 参数范围逐项边界。 */
    {
        static const uint32_t bad_post[] = {4U, 61U, 0U, 100U};
        static const uint32_t bad_shift[] = {7U, 17U};
        static const uint32_t bad_rms[] = {2U, 5U, 12U, 32U};
        static const uint32_t bad_min[] = {0U, 2049U};
        static const uint32_t bad_mult[] = {255U, 4097U};
        static const uint32_t bad_confirm[] = {0U, 17U};
        uint32_t i;
        for (i = 0U; i < 4U; ++i) { ResetAll(); ctx = DefaultContext(); cfg = DefaultConfig(); cfg.post_ms = bad_post[i];
            assert(Send(&ctx, 1U, &(Request){.opcode = 1U, .nonce = 7U, .cfg = cfg}) == (uint32_t)BOARD_INVALID); }
        for (i = 0U; i < 2U; ++i) { ResetAll(); ctx = DefaultContext(); cfg = DefaultConfig(); cfg.dc_shift = bad_shift[i];
            assert(Send(&ctx, 1U, &(Request){.opcode = 1U, .nonce = 7U, .cfg = cfg}) == (uint32_t)BOARD_INVALID); }
        for (i = 0U; i < 4U; ++i) { ResetAll(); ctx = DefaultContext(); cfg = DefaultConfig(); cfg.rms_points = bad_rms[i];
            assert(Send(&ctx, 1U, &(Request){.opcode = 1U, .nonce = 7U, .cfg = cfg}) == (uint32_t)BOARD_INVALID); }
        for (i = 0U; i < 2U; ++i) { ResetAll(); ctx = DefaultContext(); cfg = DefaultConfig(); cfg.min_rms = bad_min[i];
            assert(Send(&ctx, 1U, &(Request){.opcode = 1U, .nonce = 7U, .cfg = cfg}) == (uint32_t)BOARD_INVALID); }
        for (i = 0U; i < 2U; ++i) { ResetAll(); ctx = DefaultContext(); cfg = DefaultConfig(); cfg.noise_mult_q8 = bad_mult[i];
            assert(Send(&ctx, 1U, &(Request){.opcode = 1U, .nonce = 7U, .cfg = cfg}) == (uint32_t)BOARD_INVALID); }
        for (i = 0U; i < 2U; ++i) { ResetAll(); ctx = DefaultContext(); cfg = DefaultConfig(); cfg.confirm_points = bad_confirm[i];
            assert(Send(&ctx, 1U, &(Request){.opcode = 1U, .nonce = 7U, .cfg = cfg}) == (uint32_t)BOARD_INVALID); }
        ResetAll(); ctx = DefaultContext(); cfg = DefaultConfig();
        Request zerononce = ArmRequest(0U, &cfg);
        assert(Send(&ctx, 1U, &zerononce) == (uint32_t)BOARD_INVALID);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    }

    /* 非IDLE时ARM → BUSY，且不清旧状态。 */
    ResetAll();
    ctx = DefaultContext();
    assert(Send(&ctx, 1U, &arm) == (uint32_t)BOARD_OK);
    {
        Request second = ArmRequest(0x1111ULL, &cfg);
        assert(Send(&ctx, 2U, &second) == (uint32_t)BOARD_BUSY);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
        assert(s_recorder.current_capture_id == 1U);
        assert(s_recorder.current_nonce_lo == 0x23456789U);
    }

    /* 无效/不匹配的CANCEL不会改变状态或误用busy slot。 */
    {
        Request bad_scope = CancelRequest(arm.nonce, 1U, 2U);
        assert(Send(&ctx, 3U, &bad_scope) == (uint32_t)BOARD_INVALID);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
        Request wrong_nonce = CancelRequest(arm.nonce ^ 1ULL, 1U, 0U);
        assert(Send(&ctx, 4U, &wrong_nonce) == (uint32_t)BOARD_EXPIRED);
        Request wrong_id = CancelRequest(arm.nonce, 2U, 0U);
        assert(Send(&ctx, 5U, &wrong_id) == (uint32_t)BOARD_EXPIRED);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
        Request ok_cancel = CancelRequest(arm.nonce, 1U, 0U);
        assert(Send(&ctx, 6U, &ok_cancel) == (uint32_t)BOARD_OK);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ABORTED);
    }
}

static void TestCaptureFreezeAndRelease(void)
{
    const uint64_t nonce = 0x1122334455667788ULL;
    waveform_config_t cfg = DefaultConfig();
    Request arm = ArmRequest(nonce, &cfg);
    recorder_context_t ctx = DefaultContext();
    uint32_t calls, i;
    uint32_t k0 = 11000U, p = 1500U, n = 2000U;
    uint32_t saved_freeze_a, saved_freeze_b;

    ResetAll();
    ctx.now_ms = 2000U;
    ctx.overruns = 5U;
    ctx.dma_errors = 2U;
    ctx.clock_errors = 1U;
    ctx.read_dropped = 3U;
    ctx.read_overwritten = 4U;
    assert(Send(&ctx, 10U, &arm) == (uint32_t)BOARD_OK);
    assert(s_recorder.current_capture_id == 1U);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);

    g_next_sample = 1U;
    Fill(0U, TEST_SAMPLES, 2048U);
    Fill(k0, k0 + 30U, 2248U);

    /* WARMUP进度与ARMED。 */
    FeedTo(5000U, ctx.segment); /* 送入1..4999 */
    ctx.now_ms = 2100U;
    RecorderControl_Service(&ctx);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_NONE);
    assert(s_recorder.progress_warmup == 4999U);
    assert(s_recorder.progress_post == 0U);
    assert(s_recorder.sample_count == 4999U);
    FeedTo(10017U, ctx.segment); /* 预热结束+RMS窗填满 */
    RecorderControl_Service(&ctx);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ARMED);
    assert(s_recorder.progress_warmup == 10000U);
    assert(s_recorder.heartbeat == ctx.now_ms);
    assert(s_recorder.sample_count == 10016U);
    /* ARM后改变vdda/ref（未变代次）：冻结值仍取ARM时快照。 */
    ctx.vdda_mv = 3400U;
    ctx.reference_mv = 1700U;
    /* 触发与POST进度。 */
    FeedTo(k0 + 2U, ctx.segment); /* 送入到索引11001（确认点） */
    RecorderControl_Service(&ctx);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_POST);
    assert(s_recorder.progress_post == 2U);
    FeedTo(k0 + p, ctx.segment); /* 送入k0+P-1 */
    assert(WaveformRecorder_State() == WAVEFORM_STATE_FINALIZING);
    RecorderControl_Service(&ctx); /* 第1片CRC */
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_FINALIZING);
    assert(s_recorder.freeze_publish_seq == 0U); /* FINALIZING不发布描述符 */
    calls = 1U;
    while (s_recorder.state == (uint32_t)WAVEFORM_STATE_FINALIZING && calls < 100U) {
        RecorderControl_Service(&ctx);
        ++calls;
    }
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
    assert(calls == (n + 127U) / 128U); /* 每轮Service至多128半字 */
    /* 冻结描述符：发布序号为偶数且一次+2。 */
    assert(s_recorder.freeze_publish_seq == 2U);
    assert(s_recorder.f_nonce_lo == 0x55667788U && s_recorder.f_nonce_hi == 0x11223344U);
    assert(s_recorder.f_capture_id == 1U);
    assert(s_recorder.f_segment == ctx.segment);
    assert(((uint64_t)s_recorder.f_window_first_hi << 32 | s_recorder.f_window_first_lo) == (uint64_t)k0 - 500U);
    assert(((uint64_t)s_recorder.f_trigger_hi << 32 | s_recorder.f_trigger_lo) == (uint64_t)k0);
    assert(((uint64_t)s_recorder.f_first_tick_hi << 32 | s_recorder.f_first_tick_lo) ==
           TEST_TICK_BASE + (k0 - 500U));
    assert(s_recorder.f_points == n);
    assert(s_recorder.f_oldest_offset == ((k0 - 500U) % n));
    assert(s_recorder.f_trigger_index == 500U);
    assert(s_recorder.f_crc32 == RingCrc(n));
    assert(s_recorder.f_vdda_mv == 3300U && s_recorder.f_reference_mv == 1650U);
    assert(s_recorder.f_config_generation == 10U);
    assert(s_recorder.f_power_generation == 20U);
    assert(s_recorder.f_adc_generation == 30U);
    assert(s_recorder.f_sample_hz == 100000U && s_recorder.f_channel == 5U);
    assert(s_recorder.f_differential == 1U && s_recorder.f_zero_code == 2048U);
    assert(s_recorder.f_resolution_bits == 12U && s_recorder.f_oversampling_ratio == 4U);
    assert(s_recorder.f_oversampling_shift == 2U && s_recorder.f_sample_cycles_x10 == 125U);
    assert(s_recorder.f_post_ms == 15U && s_recorder.f_dc_shift == 12U &&
           s_recorder.f_rms_points == 16U && s_recorder.f_min_rms == 16U &&
           s_recorder.f_noise_mult_q8 == 1024U && s_recorder.f_confirm_points == 2U);
    assert(s_recorder.f_dc_q16 == (2048U << 16));
    assert(s_recorder.f_noise_rms_q8 == 0U && s_recorder.f_threshold_q8 == (16U << 8));
    assert(s_recorder.f_min_code == 2048U && s_recorder.f_max_code == 2248U);
    assert(s_recorder.f_overruns == 5U && s_recorder.f_dma_errors == 2U &&
           s_recorder.f_clock_errors == 1U && s_recorder.f_read_dropped == 3U &&
           s_recorder.f_read_overwritten == 4U);
    for (i = 0U; i < RECORDER_FREEZE_RESERVED_BYTES; ++i)
        assert(s_recorder.freeze_reserved[i] == 0U);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_NONE);
    assert(s_recorder.progress_warmup == 10000U && s_recorder.progress_post == p);
    assert(s_recorder.sample_count == k0 + p - 1U);
    assert(s_recorder.qualification == ctx.qualification);
    CheckOrderedWindow(k0, 200U, 30U);

    /* READY数据不被之后的故障/资格丢失/计数变化改写；实时资格单独更新。 */
    saved_freeze_a = s_recorder.freeze_publish_seq;
    saved_freeze_b = s_recorder.f_crc32;
    ctx.qualification = 0U;
    ctx.segment = 999U;
    ctx.overruns += 9U;
    ctx.vdda_mv = 2900U;
    for (i = 0U; i < 5U; ++i) {
        ctx.now_ms += 10U;
        RecorderControl_Service(&ctx);
    }
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_NONE);
    assert(s_recorder.freeze_publish_seq == saved_freeze_a);
    assert(s_recorder.f_crc32 == saved_freeze_b);
    assert(s_recorder.f_vdda_mv == 3300U);
    assert(s_recorder.f_overruns == 5U);
    assert(s_recorder.qualification == 0U);
    assert(s_recorder.heartbeat == ctx.now_ms);
    CheckOrderedWindow(k0, 200U, 30U);

    /* READY时CANCEL → 冲突并保留数据；错误编号 → 过期。 */
    assert(Send(&ctx, 11U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_CANCEL,
                                      .nonce = nonce, .capture_id = 1U, .cancel_scope = 1U}) ==
           (uint32_t)BOARD_CONFLICT);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
    assert(s_recorder.freeze_publish_seq == saved_freeze_a);
    assert(Send(&ctx, 12U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE,
                                      .nonce = nonce ^ 1ULL, .capture_id = 1U}) ==
           (uint32_t)BOARD_EXPIRED);
    assert(Send(&ctx, 13U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE,
                                      .nonce = nonce, .capture_id = 2U}) ==
           (uint32_t)BOARD_EXPIRED);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);

    /* 正确RELEASE → IDLE；随后旧编号/旧nonce的迟到请求不影响新窗口。 */
    assert(Send(&ctx, 14U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE,
                                      .nonce = nonce, .capture_id = 1U}) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    assert(s_recorder.current_capture_id == 0U);
    {
        waveform_config_t cfg2 = DefaultConfig();
        Request arm2 = ArmRequest(0x99999999AAAAAAAAULL, &cfg2);
        ctx = DefaultContext(); /* READY后故意注入的故障上下文在此恢复 */
        Request old_release = ReleaseRequest(nonce, 1U);
        Request old_cancel = CancelRequest(nonce, 1U, 1U);
        assert(Send(&ctx, 15U, &arm2) == (uint32_t)BOARD_OK);
        assert(s_recorder.current_capture_id == 2U);
        g_next_sample = 1U;
        Fill(0U, TEST_SAMPLES, 2048U);
        FeedTo(300U, ctx.segment);
        assert(Send(&ctx, 16U, &old_release) == (uint32_t)BOARD_EXPIRED);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
        assert(s_recorder.current_capture_id == 2U && s_recorder.sample_count == 299U);
        assert(Send(&ctx, 17U, &old_cancel) == (uint32_t)BOARD_EXPIRED);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
        /* 新窗口完成第二发后发布序号再+2（偶数）。 */
        Fill(11000U, 11030U, 2248U);
        FeedTo(11000U + p, ctx.segment);
        calls = 0U;
        while (s_recorder.state != (uint32_t)WAVEFORM_STATE_READY && calls < 100U) {
            RecorderControl_Service(&ctx);
            ++calls;
        }
        assert(calls == (2000U + 127U) / 128U);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
        assert(s_recorder.freeze_publish_seq == 4U);
        assert(s_recorder.f_nonce_hi == 0x99999999U && s_recorder.f_capture_id == 2U);
        assert(Send(&ctx, 18U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE,
                                          .nonce = 0x99999999AAAAAAAAULL, .capture_id = 2U}) == (uint32_t)BOARD_OK);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    }
}

static void TestCancelScopesAndFinalizing(void)
{
    recorder_context_t ctx = DefaultContext();
    waveform_config_t cfg = DefaultConfig();
    Request arm;
    uint32_t calls;

    /* WARMUP: scope=1也允许中止；ABORTED重复CANCEL → 冲突。 */
    ResetAll();
    ctx = DefaultContext();
    cfg = DefaultConfig();
    cfg.post_ms = 5U;
    arm = ArmRequest(0xAAULL, &cfg);
    assert(Send(&ctx, 1U, &arm) == (uint32_t)BOARD_OK);
    assert(Send(&ctx, 2U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_CANCEL, .nonce = 0xAAULL,
                                     .capture_id = 1U, .cancel_scope = 1U}) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ABORTED);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_CANCELLED);
    assert(Send(&ctx, 3U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_CANCEL, .nonce = 0xAAULL,
                                     .capture_id = 1U, .cancel_scope = 1U}) == (uint32_t)BOARD_CONFLICT);
    assert(Send(&ctx, 4U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE, .nonce = 0xAAULL,
                                     .capture_id = 1U}) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);

    /* POST: scope=0 → BUSY（不丢已触发窗口），scope=1 → ABORTED。 */
    ctx = DefaultContext();
    cfg = DefaultConfig();
    cfg.post_ms = 60U;
    cfg.rms_points = 4U;
    cfg.confirm_points = 1U;
    arm = ArmRequest(0xBBULL, &cfg);
    assert(Send(&ctx, 5U, &arm) == (uint32_t)BOARD_OK);
    g_next_sample = 1U;
    Fill(0U, TEST_SAMPLES, 2048U);
    Fill(11000U, 11030U, 2248U);
    FeedTo(11000U + 61U, ctx.segment); /* 送入触发+61点 */
    RecorderControl_Service(&ctx);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_POST);
    assert(s_recorder.progress_post == 61U);
    assert(Send(&ctx, 6U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_CANCEL, .nonce = 0xBBULL,
                                     .capture_id = 2U, .cancel_scope = 0U}) == (uint32_t)BOARD_BUSY);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_POST);
    assert(Send(&ctx, 7U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_CANCEL, .nonce = 0xBBULL,
                                     .capture_id = 2U, .cancel_scope = 1U}) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ABORTED);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_CANCELLED);
    assert(s_recorder.sample_count == 11060U); /* 11..11060：已收点数保留 */
    assert(s_recorder.progress_post == 61U);
    assert(Send(&ctx, 8U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE, .nonce = 0xBBULL,
                                     .capture_id = 2U}) == (uint32_t)BOARD_OK);

    /* FINALIZING: 取消/释放都冲突；完成后READY仍拒CANCEL。 */
    ctx = DefaultContext();
    arm = ArmRequest(0xCCULL, &cfg);
    assert(Send(&ctx, 9U, &arm) == (uint32_t)BOARD_OK);
    g_next_sample = 1U;
    FeedTo(11000U + 6000U, ctx.segment); /* 到k+P-1=16999 */
    assert(WaveformRecorder_State() == WAVEFORM_STATE_FINALIZING);
    assert(Send(&ctx, 10U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_CANCEL, .nonce = 0xCCULL,
                                      .capture_id = 3U, .cancel_scope = 1U}) == (uint32_t)BOARD_CONFLICT);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_FINALIZING);
    assert(Send(&ctx, 11U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE, .nonce = 0xCCULL,
                                      .capture_id = 3U}) == (uint32_t)BOARD_CONFLICT);
    calls = 0U;
    while (s_recorder.state != (uint32_t)WAVEFORM_STATE_READY && calls < 100U) {
        RecorderControl_Service(&ctx);
        ++calls;
    }
    /* Send(seq10)/Send(seq11)各已推进一片CRC，剩余片数计入calls。 */
    assert(calls == (6500U + 127U) / 128U - 2U);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
    assert(s_recorder.freeze_publish_seq == 2U);
    assert(Send(&ctx, 12U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_CANCEL, .nonce = 0xCCULL,
                                      .capture_id = 3U, .cancel_scope = 1U}) == (uint32_t)BOARD_CONFLICT);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
    assert(Send(&ctx, 13U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE, .nonce = 0xCCULL,
                                      .capture_id = 3U}) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
}

typedef void (*perturb_fn)(recorder_context_t *ctx);

static void PerturbSegment(recorder_context_t *c) { c->segment += 1U; }
static void PerturbOverrun(recorder_context_t *c) { c->overruns += 1U; }
static void PerturbDma(recorder_context_t *c) { c->dma_errors += 1U; }
static void PerturbClock(recorder_context_t *c) { c->clock_errors += 1U; }
static void PerturbDrop(recorder_context_t *c) { c->read_dropped += 1U; }
static void PerturbOverwritten(recorder_context_t *c) { c->read_overwritten += 1U; }
static void PerturbConfig(recorder_context_t *c) { c->config_generation += 1U; }
static void PerturbPower(recorder_context_t *c) { c->power_generation += 1U; }
static void PerturbAdc(recorder_context_t *c) { c->adc_generation += 1U; }
static void PerturbQual(recorder_context_t *c) { c->qualification &= ~RECORDER_QUAL_LIGHT_CAL; }

static void TestContinuityAborts(void)
{
    struct { perturb_fn fn; waveform_reason_t reason; } cases[] = {
        {PerturbSegment, WAVEFORM_REASON_SEGMENT},
        {PerturbOverrun, WAVEFORM_REASON_STREAM_ERROR},
        {PerturbDma, WAVEFORM_REASON_STREAM_ERROR},
        {PerturbClock, WAVEFORM_REASON_STREAM_ERROR},
        {PerturbDrop, WAVEFORM_REASON_STREAM_ERROR},
        {PerturbOverwritten, WAVEFORM_REASON_STREAM_ERROR},
        {PerturbConfig, WAVEFORM_REASON_GENERATION},
        {PerturbPower, WAVEFORM_REASON_GENERATION},
        {PerturbAdc, WAVEFORM_REASON_GENERATION},
        {PerturbQual, WAVEFORM_REASON_QUALIFICATION},
    };
    uint32_t i;
    for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        recorder_context_t ctx = DefaultContext();
        waveform_config_t cfg = DefaultConfig();
        Request arm = ArmRequest(0x100ULL + i, &cfg);
        ResetAll();
        assert(Send(&ctx, 1U, &arm) == (uint32_t)BOARD_OK);
        g_next_sample = 1U;
        Fill(0U, TEST_SAMPLES, 2048U);
        FeedTo(500U, ctx.segment);
        RecorderControl_Service(&ctx);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
        cases[i].fn(&ctx);
        RecorderControl_Service(&ctx);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ABORTED);
        assert(s_recorder.reason == (uint32_t)cases[i].reason);
        assert(s_recorder.sample_count == 499U);
        assert(s_recorder.current_capture_id == 1U);
        /* 后续其它变化不改写首个原因。 */
        PerturbSegment(&ctx);
        PerturbOverrun(&ctx);
        PerturbQual(&ctx);
        RecorderControl_Service(&ctx);
        assert(s_recorder.reason == (uint32_t)cases[i].reason);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ABORTED);
        assert(Send(&ctx, 2U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE, .nonce = 0x100ULL + i,
                                         .capture_id = 1U}) == (uint32_t)BOARD_OK);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    }

    /* 同时多项变化时的原因优先级：段 > 丢样 > 代次 > 资格。 */
    {
        recorder_context_t ctx = DefaultContext();
        waveform_config_t cfg = DefaultConfig();
        Request arm = ArmRequest(0x200ULL, &cfg);
        ResetAll();
        assert(Send(&ctx, 1U, &arm) == (uint32_t)BOARD_OK);
        g_next_sample = 1U;
        Fill(0U, TEST_SAMPLES, 2048U);
        FeedTo(100U, ctx.segment);
        PerturbOverrun(&ctx); PerturbConfig(&ctx); PerturbQual(&ctx);
        RecorderControl_Service(&ctx);
        assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_STREAM_ERROR);
        assert(Send(&ctx, 2U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE, .nonce = 0x200ULL,
                                         .capture_id = 1U}) == (uint32_t)BOARD_OK);
    }
    {
        recorder_context_t ctx = DefaultContext();
        waveform_config_t cfg = DefaultConfig();
        Request arm = ArmRequest(0x201ULL, &cfg);
        ResetAll();
        assert(Send(&ctx, 1U, &arm) == (uint32_t)BOARD_OK);
        g_next_sample = 1U;
        Fill(0U, TEST_SAMPLES, 2048U);
        FeedTo(100U, ctx.segment);
        PerturbConfig(&ctx); PerturbQual(&ctx);
        RecorderControl_Service(&ctx);
        assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_GENERATION);
        assert(Send(&ctx, 2U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE, .nonce = 0x201ULL,
                                         .capture_id = 1U}) == (uint32_t)BOARD_OK);
    }
    {
        recorder_context_t ctx = DefaultContext();
        waveform_config_t cfg = DefaultConfig();
        Request arm = ArmRequest(0x202ULL, &cfg);
        ResetAll();
        assert(Send(&ctx, 1U, &arm) == (uint32_t)BOARD_OK);
        g_next_sample = 1U;
        Fill(0U, TEST_SAMPLES, 2048U);
        FeedTo(100U, ctx.segment);
        PerturbSegment(&ctx); PerturbOverrun(&ctx); PerturbConfig(&ctx); PerturbQual(&ctx);
        RecorderControl_Service(&ctx);
        assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_SEGMENT);
    }
}

static void TestFinalizingToleratesLaterFaults(void)
{
    recorder_context_t ctx = DefaultContext();
    waveform_config_t cfg = DefaultConfig();
    Request arm = ArmRequest(0x303ULL, &cfg);
    uint32_t calls = 0U, i;
    ResetAll();
    ctx.overruns = 7U;
    assert(Send(&ctx, 1U, &arm) == (uint32_t)BOARD_OK);
    g_next_sample = 1U;
    Fill(0U, TEST_SAMPLES, 2048U);
    Fill(11000U, 11030U, 2248U);
    FeedTo(11000U + 1500U, ctx.segment);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_FINALIZING);
    /* 冻结后发生供电/误差/完整性故障：仍应完成CRC与READY，另报告当前故障。 */
    ctx.qualification = 0U;
    ctx.segment = 777U;
    ctx.overruns = 99U;
    ctx.power_generation = 55U;
    ctx.vdda_mv = 3100U;
    while (s_recorder.state != (uint32_t)WAVEFORM_STATE_READY && calls < 100U) {
        RecorderControl_Service(&ctx);
        ++calls;
    }
    assert(calls == (2000U + 127U) / 128U);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_NONE);
    assert(s_recorder.freeze_publish_seq == 2U);
    assert(s_recorder.f_overruns == 7U);          /* 冻结快照 */
    assert(s_recorder.f_power_generation == 20U);
    assert(s_recorder.f_vdda_mv == 3300U);
    assert(s_recorder.f_crc32 == RingCrc(2000U));
    assert(s_recorder.qualification == 0U);       /* 实时故障单独可见 */
    for (i = 0U; i < RECORDER_FREEZE_RESERVED_BYTES; ++i)
        assert(s_recorder.freeze_reserved[i] == 0U);
    assert(Send(&ctx, 2U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE, .nonce = 0x303ULL,
                                     .capture_id = 1U}) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
}

static void TestOccupyingAndAbortUnfinished(void)
{
    recorder_context_t ctx = DefaultContext();
    waveform_config_t cfg = DefaultConfig();
    Request arm = ArmRequest(0x404ULL, &cfg);
    ResetAll();
    assert(!RecorderControl_IsOccupying());
    assert(Send(&ctx, 1U, &arm) == (uint32_t)BOARD_OK);
    assert(RecorderControl_IsOccupying());
    RecorderControl_AbortUnfinished(WAVEFORM_REASON_QUALIFICATION);
    RecorderControl_Service(&ctx);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ABORTED);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_QUALIFICATION);
    assert(RecorderControl_IsOccupying()); /* ABORTED须RELEASE确认后才释放 */
    RecorderControl_AbortUnfinished(WAVEFORM_REASON_CANCELLED);
    RecorderControl_Service(&ctx);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_QUALIFICATION); /* 首个原因保留 */
    assert(Send(&ctx, 2U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE, .nonce = 0x404ULL,
                                     .capture_id = 1U}) == (uint32_t)BOARD_OK);
    assert(!RecorderControl_IsOccupying());

    /* FINALIZING/READY不受AbortUnfinished影响（READY数据不被改写）。 */
    ctx = DefaultContext();
    arm = ArmRequest(0x405ULL, &cfg);
    assert(Send(&ctx, 3U, &arm) == (uint32_t)BOARD_OK);
    g_next_sample = 1U;
    Fill(0U, TEST_SAMPLES, 2048U);
    Fill(11000U, 11030U, 2248U);
    FeedTo(11000U + 1500U, ctx.segment);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_FINALIZING);
    RecorderControl_AbortUnfinished(WAVEFORM_REASON_QUALIFICATION);
    assert(WaveformRecorder_State() == WAVEFORM_STATE_FINALIZING);
    while (s_recorder.state != (uint32_t)WAVEFORM_STATE_READY)
        RecorderControl_Service(&ctx);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
    RecorderControl_AbortUnfinished(WAVEFORM_REASON_QUALIFICATION);
    RecorderControl_Service(&ctx);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_NONE);
    assert(s_recorder.f_crc32 == RingCrc(2000U));
    assert(Send(&ctx, 4U, &(Request){.opcode = (uint32_t)RECORDER_OPCODE_RELEASE, .nonce = 0x405ULL,
                                     .capture_id = 2U}) == (uint32_t)BOARD_OK);
}

static void TestRunToReadyHelper(void)
{
    uint32_t capture_id = 0U, calls;
    ResetAll();
    calls = RunToReady(0x505ULL, &capture_id);
    assert(capture_id == 1U);
    assert(calls == (2000U + 127U) / 128U);
    assert(s_recorder.freeze_publish_seq == 2U);
    assert(s_recorder.f_capture_id == 1U);
    assert(s_recorder.f_oldest_offset == (10500U % 2000U));
    assert(s_recorder.f_min_code == 2048U && s_recorder.f_max_code == 2248U);
    CheckOrderedWindow(11000U, 200U, 30U);
}

int main(void)
{
    TestInitAndLayout();
    TestRequestHandshake();
    TestArmValidation();
    TestCaptureFreezeAndRelease();
    TestCancelScopesAndFinalizing();
    TestContinuityAborts();
    TestFinalizingToleratesLaterFaults();
    TestOccupyingAndAbortUnfinished();
    TestRunToReadyHelper();
    puts("PASS: recorder control protocol (identity, layout, handshake, qualification, freeze, abort, release)");
    return 0;
}
