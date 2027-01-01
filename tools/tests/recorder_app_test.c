/* 录制集成测试：真实ADC消费路径 + 真实应用状态机，仅用窄mock产生受控样本。
 * 场景：normal（ARM→维护BUSY→真实切片→READY→冻结/F07→RELEASE）、
 * cancel_wait（ARMED取消不停止ADC/不改发射）、stop_priority（STOP优先中止）、
 * emitter_priority（关光优先中止、资格丢失后拒绝ARM）。 */
#include "mock_runtime.h"
#include "main_app.h"
#include "adc_stream.h"
#include "emitter_pwm.h"
#include "power_monitor.h"
#include "startup_cal.h"
#include "recorder_control.h"
#include "waveform_recorder.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t Crc32Byte(uint32_t crc, uint8_t byte)
{
    uint32_t i;
    crc ^= (uint32_t)byte;
    for (i = 0U; i < 8U; ++i)
        crc = ((crc & 1U) != 0U) ? ((crc >> 1U) ^ 0xEDB88320UL) : (crc >> 1U);
    return crc;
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

static uint32_t StructRequestCrc(void)
{
    const volatile uint8_t *base = (const volatile uint8_t *)&s_recorder;
    uint32_t crc = 0xFFFFFFFFUL, off;
    for (off = (uint32_t)offsetof(recorder_shared_t, request_seq);
         off < (uint32_t)offsetof(recorder_shared_t, request_crc); ++off)
        crc = Crc32Byte(crc, base[off]);
    return crc ^ 0xFFFFFFFFUL;
}

typedef struct {
    uint32_t post_ms, dc_shift, rms_points, min_rms, noise_mult_q8, confirm_points;
} RecConfig;

static RecConfig DefaultConfig(void)
{
    RecConfig c = {15U, 12U, 16U, 16U, 1024U, 2U};
    return c;
}

static void WaitStage(app_startup_stage_t stage, uint32_t milliseconds)
{
    uint32_t started = HAL_GetTick();
    if (stage == APP_START_READY)
        milliseconds += 120000U;
    while (HAL_GetTick() - started < milliseconds) {
        Mock_AppStep(s_app.startup_stage >= APP_START_HP_OFF ? 100U : 5U);
        if (s_app.startup_stage == (uint32_t)stage)
            return;
    }
    fprintf(stderr, "wanted stage %u got %u ADC=%u cal=%u faults=%x pending=%x\n",
            (unsigned)stage, (unsigned)s_app.startup_stage, (unsigned)s_adc.startup_stage,
            (unsigned)s_cal.status, (unsigned)s_app.faults, (unsigned)s_app.pending_mask);
    assert(false);
}

static void CommandExpect(uint32_t command, uint32_t arg0, uint32_t arg1, board_result_t expected)
{
    s_app.arg0 = arg0;
    s_app.arg1 = arg1;
    s_app.command = command;
    Mock_AppStep(5U);
    if (s_app.command_result != (uint32_t)expected)
        fprintf(stderr, "cmd %u result %u expected %u\n", (unsigned)command,
                (unsigned)s_app.command_result, (unsigned)expected);
    assert(s_app.command_result == (uint32_t)expected);
}

static void WriteRequest(uint32_t seq, uint32_t opcode, uint64_t nonce, uint32_t capture_id,
                         const RecConfig *cfg, uint32_t scope)
{
    uint32_t i;
    s_recorder.request_seq = seq;
    s_recorder.opcode = opcode;
    s_recorder.nonce_lo = (uint32_t)(nonce & 0xFFFFFFFFULL);
    s_recorder.nonce_hi = (uint32_t)(nonce >> 32);
    s_recorder.capture_id = capture_id;
    s_recorder.post_ms = cfg != NULL ? cfg->post_ms : 0U;
    s_recorder.dc_shift = cfg != NULL ? cfg->dc_shift : 0U;
    s_recorder.rms_points = cfg != NULL ? cfg->rms_points : 0U;
    s_recorder.min_rms = cfg != NULL ? cfg->min_rms : 0U;
    s_recorder.noise_mult_q8 = cfg != NULL ? cfg->noise_mult_q8 : 0U;
    s_recorder.confirm_points = cfg != NULL ? cfg->confirm_points : 0U;
    s_recorder.cancel_scope = scope;
    for (i = 0U; i < RECORDER_REQUEST_RESERVED_BYTES; ++i)
        s_recorder.request_reserved[i] = 0U;
    s_recorder.request_crc = StructRequestCrc();
    s_recorder.command = seq;
}

static uint32_t AwaitAck(uint32_t seq)
{
    uint32_t i;
    for (i = 0U; i < 200U; ++i) {
        Mock_AppStep(5U);
        if (s_recorder.ack_seq == seq)
            return s_recorder.result;
    }
    fprintf(stderr, "ack timeout seq=%u ack=%u state=%u\n", (unsigned)seq,
            (unsigned)s_recorder.ack_seq, (unsigned)s_recorder.state);
    assert(false);
    return 0U;
}

static uint32_t SendArm(uint32_t seq, uint64_t nonce, const RecConfig *cfg)
{
    WriteRequest(seq, (uint32_t)RECORDER_OPCODE_ARM, nonce, 0U, cfg, 0U);
    return AwaitAck(seq);
}

static uint32_t SendCancel(uint32_t seq, uint64_t nonce, uint32_t capture_id, uint32_t scope)
{
    WriteRequest(seq, (uint32_t)RECORDER_OPCODE_CANCEL, nonce, capture_id, NULL, scope);
    return AwaitAck(seq);
}

static uint32_t SendRelease(uint32_t seq, uint64_t nonce, uint32_t capture_id)
{
    WriteRequest(seq, (uint32_t)RECORDER_OPCODE_RELEASE, nonce, capture_id, NULL, 0U);
    return AwaitAck(seq);
}

static void BootReady(void)
{
    Mock_Init();
    App_Init();
    WaitStage(APP_START_READY, 8000U);
    assert(s_app.startup_stage == APP_START_READY);
    assert(s_app.light_cal_valid == 1U && s_cal.valid == 1U);
    assert(EmitterPwm_IsEnabled() && s_emitter.high_us == s_emitter.period_us);
    assert(AdcStream_IsRunning());
    assert(s_recorder.magic == RECORDER_MAGIC && s_recorder.abi == RECORDER_ABI);
    assert(s_recorder.struct_size == (uint32_t)sizeof(recorder_shared_t));
    assert(s_recorder.ring_capacity == WAVEFORM_RING_CAPACITY);
    assert(s_recorder.ring_address == (uint32_t)(uintptr_t)g_waveform_ring);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    assert(s_recorder.qualification == RECORDER_QUAL_REQUIRED);
    assert(s_recorder.freeze_publish_seq == 0U);
    /* CAN离线不影响本地资格与录制。 */
    assert(s_app.communication_ready == 0U);
    assert(!RecorderControl_IsOccupying());
}

static void WaitRecorderState(uint32_t target, uint32_t ms)
{
    uint32_t started = HAL_GetTick();
    while (HAL_GetTick() - started < ms) {
        Mock_AppStep(100U);
        if (s_recorder.state == target)
            return;
    }
    fprintf(stderr, "recorder state=%u want=%u reason=%u count=%u progress=%u/%u qual=%x stage=%u faults=%x\n",
            (unsigned)s_recorder.state, (unsigned)target, (unsigned)s_recorder.reason,
            (unsigned)s_recorder.sample_count, (unsigned)s_recorder.progress_warmup,
            (unsigned)s_recorder.progress_post, (unsigned)s_recorder.qualification,
            (unsigned)s_app.startup_stage, (unsigned)s_app.faults);
    assert(false);
}

static void TestNormal(void)
{
    RecConfig cfg = DefaultConfig();
    const uint64_t nonce = 0x1122334455667788ULL;
    uint32_t i, window_first, oldest, k_expected;
    uint32_t vdda, ref, config_gen, power_gen, adc_gen;
    uint16_t ring_snapshot[2000];
    uint32_t freeze_snapshot[8];
    uint32_t samples_before, consumer_before;

    BootReady();
    vdda = s_app.vdda_mv;
    ref = s_app.reference_mv;
    config_gen = s_app.config_generation;
    power_gen = s_power.generation;
    adc_gen = s_adc.calibrations;
    assert(vdda != 0U && ref != 0U);
    assert(mock.can_release == false);

    /* 受控样本：基值2048，约在ARM后105 ms处出现30点+200阶跃。 */
    mock.recording_pattern = true;
    mock.recording_base = 2048U;
    mock.recording_step_length = 30U;
    mock.recording_step_delta = 200;
    mock.recording_step_index = (uint64_t)mock.written + 10600ULL;
    k_expected = (uint32_t)mock.recording_step_index; /* 样本段索引 = written+1 */

    assert(SendArm(1U, nonce, &cfg) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
    assert(s_recorder.current_capture_id == 1U);
    assert(s_recorder.current_nonce_lo == 0x55667788U && s_recorder.current_nonce_hi == 0x11223344U);
    assert(RecorderControl_IsOccupying());

    /* 录制占用期间：普通采样/光源/校准/Flash维护BUSY；明确停止/关光除外。 */
    CommandExpect(APP_CMD_RECOVER, 0U, 0U, BOARD_BUSY);
    CommandExpect(APP_CMD_DIAGNOSTIC, ADC_DIAGNOSTIC_VREFINT, 0U, BOARD_BUSY);
    CommandExpect(APP_CMD_EMITTER_CONFIG, 1000U, 500U, BOARD_BUSY);
    CommandExpect(APP_CMD_EMITTER_ENABLE, 0U, 0U, BOARD_BUSY);
    CommandExpect(APP_CMD_START, 0U, 0U, BOARD_BUSY);
    CommandExpect(APP_CMD_APPLY_CONFIG, 1U, 0U, BOARD_BUSY);
    CommandExpect(APP_CMD_CANCEL_CAL, 0U, 0U, BOARD_BUSY);
    CommandExpect(APP_CMD_HIGHPASS_CAL, 1U, 0U, BOARD_BUSY);
    CommandExpect(APP_CMD_SAVE_CAL, 1U, 0U, BOARD_BUSY);
    {
        uint32_t job = 0U;
        assert(App_HighpassRequest(true, 1U, &job) == BOARD_BUSY);
        assert(App_CalibrationSave(0U) == BOARD_BUSY);
    }
    /* 非采样/光源类只读或指示操作不受影响。 */
    CommandExpect(APP_CMD_DAC, 2000U, 0U, BOARD_OK);
    CommandExpect(APP_CMD_COMPARATOR, 0U, 0U, BOARD_OK);
    CommandExpect(APP_CMD_LED_TEST, 0U, 0U, BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
    assert(s_cal.valid == 1U && EmitterPwm_IsEnabled() && AdcStream_IsRunning());
    assert(s_app.startup_stage == APP_START_READY);

    WaitRecorderState((uint32_t)WAVEFORM_STATE_READY, 200000U);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_NONE);
    assert(s_recorder.freeze_publish_seq == 2U);
    assert(s_recorder.f_capture_id == 1U);
    assert(s_recorder.f_nonce_lo == 0x55667788U && s_recorder.f_nonce_hi == 0x11223344U);
    assert(s_recorder.f_points == 2000U);
    assert(s_recorder.f_trigger_index == 500U);
    assert(s_recorder.f_trigger_hi == 0U && s_recorder.f_trigger_lo == k_expected);
    window_first = (uint32_t)((((uint64_t)s_recorder.f_window_first_hi << 32) | s_recorder.f_window_first_lo));
    assert(window_first == k_expected - 500U);
    oldest = s_recorder.f_oldest_offset;
    assert(oldest == (window_first % 2000U));
    assert(s_recorder.f_crc32 == RingCrc(2000U));
    assert(s_recorder.f_vdda_mv == vdda && s_recorder.f_reference_mv == ref);
    assert(s_recorder.f_config_generation == config_gen);
    assert(s_recorder.f_power_generation == power_gen);
    assert(s_recorder.f_adc_generation == adc_gen);
    assert(s_recorder.f_sample_hz == 100000U && s_recorder.f_channel == 5U);
    assert(s_recorder.f_differential == 1U && s_recorder.f_zero_code == 2048U);
    assert(s_recorder.f_resolution_bits == 12U && s_recorder.f_oversampling_ratio == 4U);
    assert(s_recorder.f_oversampling_shift == 2U && s_recorder.f_sample_cycles_x10 == 125U);
    assert(s_recorder.f_post_ms == 15U && s_recorder.f_rms_points == 16U &&
           s_recorder.f_confirm_points == 2U && s_recorder.f_min_rms == 16U &&
           s_recorder.f_noise_mult_q8 == 1024U && s_recorder.f_dc_shift == 12U);
    assert(s_recorder.f_dc_q16 == (2048U << 16));
    assert(s_recorder.f_noise_rms_q8 == 0U && s_recorder.f_threshold_q8 == (16U << 8));
    assert(s_recorder.f_min_code == 2048U && s_recorder.f_max_code == 2248U);
    assert(s_recorder.f_overruns == 0U && s_recorder.f_dma_errors == 0U &&
           s_recorder.f_clock_errors == 0U && s_recorder.f_read_dropped == 0U &&
           s_recorder.f_read_overwritten == 0U);
    assert(s_recorder.progress_warmup == 10000U && s_recorder.progress_post == 1500U);
    assert(s_recorder.qualification == RECORDER_QUAL_REQUIRED);
    for (i = 0U; i < 2000U; ++i) {
        uint32_t index = window_first + i;
        uint32_t expected = (index >= k_expected && index < k_expected + 30U) ? 2248U : 2048U;
        uint32_t actual = g_waveform_ring[(oldest + i) % 2000U];
        if (actual != expected) {
            fprintf(stderr, "ordered mismatch i=%u index=%u expected=%u actual=%u k=%u wf=%u oldest=%u\n",
                    (unsigned)i, (unsigned)index, (unsigned)expected, (unsigned)actual,
                    (unsigned)k_expected, (unsigned)window_first, (unsigned)oldest);
            assert(false);
        }
    }

    /* F07: 冻结后继续运行超过81.92 ms DMA环周期，窗口与描述符保持不变，ADC继续推进。 */
    memcpy(ring_snapshot, (const void *)g_waveform_ring, sizeof(ring_snapshot));
    freeze_snapshot[0] = s_recorder.freeze_publish_seq;
    freeze_snapshot[1] = s_recorder.f_crc32;
    freeze_snapshot[2] = s_recorder.f_trigger_lo;
    freeze_snapshot[3] = s_recorder.f_window_first_lo;
    freeze_snapshot[4] = s_recorder.f_oldest_offset;
    freeze_snapshot[5] = s_recorder.f_min_code;
    freeze_snapshot[6] = s_recorder.f_max_code;
    freeze_snapshot[7] = s_recorder.f_points;
    samples_before = s_adc.samples;
    consumer_before = s_adc.consumer_pos;
    Mock_AppFor(200000U);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_READY);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_NONE);
    assert(s_recorder.freeze_publish_seq == freeze_snapshot[0]);
    assert(s_recorder.f_crc32 == freeze_snapshot[1]);
    assert(s_recorder.f_trigger_lo == freeze_snapshot[2]);
    assert(s_recorder.f_window_first_lo == freeze_snapshot[3]);
    assert(s_recorder.f_oldest_offset == freeze_snapshot[4]);
    assert(s_recorder.f_min_code == freeze_snapshot[5] && s_recorder.f_max_code == freeze_snapshot[6]);
    assert(s_recorder.f_points == freeze_snapshot[7]);
    assert(memcmp(ring_snapshot, (const void *)g_waveform_ring, sizeof(ring_snapshot)) == 0);
    assert(s_adc.samples > samples_before + 10000U);
    assert(s_adc.consumer_pos != consumer_before);
    assert(s_adc.overruns == 0U && s_adc.dma_errors == 0U && s_adc.clock_errors == 0U &&
           s_adc.read_dropped == 0U && s_adc.read_overwritten == 0U);
    assert(s_app.startup_stage == APP_START_READY && s_cal.valid == 1U);

    /* RELEASE匹配编号后回IDLE；旧编号RELEASE不影响状态。 */
    assert(SendRelease(2U, nonce, 1U) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    assert(s_recorder.current_capture_id == 0U && s_recorder.current_nonce_lo == 0U);
    assert(!RecorderControl_IsOccupying());
    assert(SendRelease(3U, nonce, 1U) == (uint32_t)BOARD_EXPIRED);
    puts("PASS: recorder normal (real ADC path, ARM gating, READY window/CRC, F07 frozen, release)");
}

static void TestCancelWait(void)
{
    RecConfig cfg = DefaultConfig();
    const uint64_t nonce = 0xA1B2C3D4E5F60718ULL;
    uint32_t segment;

    BootReady();
    mock.recording_pattern = true;
    mock.recording_base = 2048U;
    mock.recording_step_length = 0U;
    mock.recording_step_delta = 0;
    mock.recording_step_index = UINT64_MAX;
    segment = s_adc.segment;
    assert(SendArm(1U, nonce, &cfg) == (uint32_t)BOARD_OK);
    WaitRecorderState((uint32_t)WAVEFORM_STATE_ARMED, 150000U);
    assert(s_recorder.progress_warmup == 10000U && s_recorder.progress_post == 0U);
    assert(s_recorder.sample_count >= 10016U);
    /* 取消等待只中止本次尝试：不停ADC、不改发射、不丢有光静态资格。 */
    assert(SendCancel(2U, nonce, 1U, 0U) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ABORTED);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_CANCELLED);
    assert(s_recorder.sample_count >= 10016U);
    assert(AdcStream_IsRunning() && s_adc.segment == segment);
    assert(EmitterPwm_IsEnabled() && s_emitter.high_us == s_emitter.period_us);
    assert(s_app.startup_stage == APP_START_READY && s_cal.valid == 1U);
    assert(RecorderControl_IsOccupying()); /* ABORTED须RELEASE确认 */
    assert(SendRelease(3U, nonce, 1U) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    assert(!RecorderControl_IsOccupying());
    /* 仍有完整资格，可立即重新ARM（新nonce/新编号）。 */
    assert(SendArm(4U, nonce + 1U, &cfg) == (uint32_t)BOARD_OK);
    assert(s_recorder.current_capture_id == 2U);
    assert(SendCancel(5U, nonce + 1U, 2U, 0U) == (uint32_t)BOARD_OK);
    assert(SendRelease(6U, nonce + 1U, 2U) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    puts("PASS: recorder cancel_wait (cancel armed without stopping ADC or emitter, re-arm new id)");
}

static void TestStopPriority(void)
{
    RecConfig cfg = DefaultConfig();
    const uint64_t nonce = 0x0F0E0D0C0B0A0908ULL;

    BootReady();
    mock.recording_pattern = true;
    mock.recording_base = 2048U;
    mock.recording_step_length = 0U;
    mock.recording_step_index = UINT64_MAX;
    assert(SendArm(1U, nonce, &cfg) == (uint32_t)BOARD_OK);
    Mock_AppFor(20000U); /* 2000点：仍在WARMUP */
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_WARMUP);
    assert(s_recorder.sample_count > 1000U);
    /* 明确STOP具有优先权：先ABORTED，再执行原安全动作。 */
    CommandExpect(APP_CMD_STOP, 0U, 0U, BOARD_OK);
    assert(s_app.startup_stage == APP_START_STOPPED);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ABORTED);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_QUALIFICATION);
    assert(s_recorder.sample_count > 1000U); /* 已收点数保留 */
    assert(s_recorder.current_capture_id == 1U);
    Mock_AppFor(2000U);
    assert(AdcStream_State() == ADC_STREAM_STOPPED && !AdcStream_IsRunning());
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ABORTED);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_QUALIFICATION);
    assert(SendRelease(2U, nonce, 1U) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    assert(!RecorderControl_IsOccupying());
    puts("PASS: recorder stop_priority (explicit STOP aborts unfinished capture first)");
}

static void TestEmitterPriority(void)
{
    RecConfig cfg = DefaultConfig();
    const uint64_t nonce = 0x5555AAAA3333CCCCULL;
    uint32_t job = 0U;

    BootReady();
    mock.recording_pattern = true;
    mock.recording_base = 2048U;
    mock.recording_step_length = 0U;
    mock.recording_step_index = UINT64_MAX;
    assert(SendArm(1U, nonce, &cfg) == (uint32_t)BOARD_OK);
    Mock_AppFor(120000U); /* 约12000点：已ARMED等待 */
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ARMED);
    CommandExpect(APP_CMD_EMITTER_DISABLE, 0U, 0U, BOARD_OK);
    assert(mock.emitter_pin_low && !EmitterPwm_IsEnabled());
    assert(s_app.startup_stage == APP_START_RAW && s_cal.valid == 0U);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_ABORTED);
    assert(s_recorder.reason == (uint32_t)WAVEFORM_REASON_QUALIFICATION);
    assert(s_recorder.current_capture_id == 1U && s_recorder.sample_count > 10000U);
    assert(AdcStream_IsRunning()); /* 关光不停止ADC采样 */
    /* 资格缺失时拒绝ARM并显示缺失位；随后旧编号RELEASE仍可确认。 */
    assert((s_recorder.qualification & RECORDER_QUAL_REQUIRED) != RECORDER_QUAL_REQUIRED);
    assert((s_recorder.qualification & RECORDER_QUAL_EMITTER_FULL) == 0U);
    assert((s_recorder.qualification & RECORDER_QUAL_LIGHT_CAL) == 0U);
    assert(SendRelease(2U, nonce, 1U) == (uint32_t)BOARD_OK);
    assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
    {
        uint32_t w0 = (uint32_t)mock.written;
        (void)w0;
        Mock_AppFor(10000U); /* 让资格位在下一轮同步 */
        assert(SendArm(3U, nonce + 1U, &cfg) == (uint32_t)BOARD_NOT_READY);
        assert(s_recorder.state == (uint32_t)WAVEFORM_STATE_IDLE);
        assert(s_recorder.current_capture_id == 0U);
        assert((s_recorder.qualification & RECORDER_QUAL_STAGE_READY) == 0U);
    }
    assert(App_HighpassRequest(true, 1U, &job) == BOARD_NOT_READY || job == 0U);
    puts("PASS: recorder emitter_priority (light-off aborts first, qualification gates ARM)");
}

int main(int argc, char **argv)
{
    const char *scenario = argc > 1 ? argv[1] : "normal";
    if (strcmp(scenario, "normal") == 0)
        TestNormal();
    else if (strcmp(scenario, "cancel_wait") == 0)
        TestCancelWait();
    else if (strcmp(scenario, "stop_priority") == 0)
        TestStopPriority();
    else if (strcmp(scenario, "emitter_priority") == 0)
        TestEmitterPriority();
    else {
        fprintf(stderr, "unknown scenario %s\n", scenario);
        return 1;
    }
    return 0;
}
