#include "mock_runtime.h"
#include "mock_flash.h"
#include "main_app.h"
#include "gate_app.h"
#include "gate_detector.h"
#include "gate_profile_store.h"
#include "gate_package.h"
#include "cal_store.h"
#include "adc_stream.h"
#include "power_monitor.h"
#include "emitter_pwm.h"
#include "shot_report.h"
#include "pulse_out.h"
#include "sample_clock.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

extern const uint8_t g_gate_profile_builtin[GATE_PROFILE_SIZE];
static uint16_t waveform[10000];

#ifdef MOCK_REAL_PULSE_OUT
typedef struct {
    uint64_t ticks, us;
    uint32_t generation, segment, events;
} pulse_time_reference_t;

static pulse_time_reference_t PulseReference(void)
{
    sample_clock_snapshot_t snapshot;
    assert(SampleClock_CaptureSnapshot(&snapshot, NULL, NULL) == BOARD_OK);
    pulse_time_reference_t ref = {snapshot.ticks,
        mock.microseconds - mock.microseconds % BOARD_TICK_US,
        snapshot.generation, s_adc.segment, mock.shot_events};
    assert(snapshot.base != 0U && s_adc.segment >= 2U);
    return ref;
}

static void CheckEventEdges(const pulse_time_reference_t *ref, uint32_t epoch)
{
    assert(s_adc.segment == ref->segment && SampleClock_Generation() == ref->generation);
    assert(mock.shot_events == ref->events + 1U && mock.shot_event.epoch == epoch);
    assert(mock.shot_event.flags ==
        (SHOT_CENTER_VALID | SHOT_EXIT_VALID | SHOT_CENTER_OUTPUT | SHOT_EXIT_OUTPUT));
    for (uint32_t field = 0U; field < 2U; ++field) {
        uint32_t ch = field == 0U ? PULSE_CENTER : PULSE_EXIT;
        uint64_t estimate_q8 = mock.shot_event.time_q8[field];
        uint64_t target_q8 = mock.shot_event.time_q8[field + SHOT_OUTPUT_TIME_BASE];
        uint64_t expected_us = ref->us + ((target_q8 >> 8U) - ref->ticks) * BOARD_TICK_US;
        assert((target_q8 & 255U) == 0U);
        assert(target_q8 - estimate_q8 >= (uint64_t)GATE_OUTPUT_DELAY_TICKS * 256U);
        assert(target_q8 - estimate_q8 < (uint64_t)GATE_OUTPUT_DELAY_TICKS * 256U + 256U);
        assert(mock.pulse_rise_us[ch] == expected_us);
        assert(mock.pulse_fall_us[ch] - mock.pulse_rise_us[ch] == BOARD_PULSE_WIDTH_TICKS * BOARD_TICK_US);
        assert(!mock.pulse_level[ch]);
    }
    printf("EDGE: segment=%u generation=%u CAN targets match both GPIO rises; delay=30ms+ceil(<10us), width=50us\n",
           ref->segment, ref->generation);
}
#endif

static void Wait(app_startup_stage_t stage, uint32_t ms)
{
    uint32_t started = HAL_GetTick();
    while (HAL_GetTick() - started < ms) {
        Mock_AppStep(s_app.startup_stage >= APP_START_HP_OFF ? 100U : 5U);
        if (s_app.startup_stage == (uint32_t)stage) return;
    }
    fprintf(stderr, "wanted=%u got=%u faults=%x store=%u/%u cal=%u/%u\n",
            (unsigned)stage, (unsigned)s_app.startup_stage, (unsigned)s_app.faults,
            (unsigned)s_store.state, (unsigned)s_store.reason,
            (unsigned)s_cal.status, (unsigned)s_cal.reason);
    assert(false);
}

static void Command(uint32_t command, uint32_t arg0, board_result_t expected)
{
    s_app.arg0 = arg0;
    s_app.command = command;
    Mock_AppStep(100U);
    assert(s_app.command_result == (uint32_t)expected);
}

static void MakeWaveform(uint32_t baseline, uint32_t start, uint32_t n)
{
    uint32_t width = 115U, tau = 10U;
    double g = log(9.0) / (0.085 * (double)width);
    double pole = exp(-1.0 / (100.0 * (double)tau));
    double z_prev = 0.0, u_prev = 0.0;
    for (uint32_t i = 0U; i < n; ++i) {
        double k = (double)i;
        double z = 0.5 * (tanh(g * (k - (double)start)) -
                          tanh(g * (k - (double)start - (double)width)));
        double u = z - z_prev + pole * u_prev;
        z_prev = z;
        u_prev = u;
        double value = (double)baseline - 660.0 * u +
            15.0 * sin(2.0 * 3.14159265358979323846 * 0.317 * k) * (1.0 - z);
        long v = (long)floor(value + 0.5);
        if (v < 0) v = 0;
        if (v > 4095) v = 4095;
        waveform[i] = (uint16_t)v;
    }
}


/* 下列用例每次在独立进程启动，避免持久化与驱动静态状态相互掩盖。 */
static void StartScenario(uint32_t mode, uint32_t epoch)
{
    Mock_Init(); mock.can_release = true; App_Init();
    Wait(APP_START_READY, 8000U);
    Mock_AppFor(2000U);
    if (epoch != 0U) {
        assert(GateApp_SetEpoch(epoch) == BOARD_OK);
        Mock_AppFor(1000U);
    }
    assert(GateApp_RequestMode(mode, true) == BOARD_OK);
    Mock_AppFor(1000U);
    MakeWaveform(2080U, 5000U, 10000U);
    mock.waveform = waveform; mock.waveform_len = 10000U;
    mock.waveform_pos = 0U; mock.waveform_active = true;
}

static void AwaitCandidate(void)
{
    for (uint32_t i = 0U; i < 30000U && GateDetector_Diagnostics()->tasks_created == 0U; ++i)
        Mock_AppStep(5U);
    assert(GateDetector_Diagnostics()->tasks_created == 1U);
    assert(s_gate.confirmed_count == 0U);
}

static void AwaitAttempt(void)
{
    for (uint32_t i = 0U; i < 30000U && mock.pulse_pair_calls == 0U; ++i)
        Mock_AppStep(5U);
    assert(mock.pulse_pair_calls == 1U);
}

static void AssertFaultOff(uint32_t reason, uint32_t cancels_before)
{
    assert(s_gate.mode == GATE_MODE_OFF && s_gate.epoch == 0U);
    assert(s_gate.detector_ready == 0U && s_gate.measurement_ready == 0U);
    assert(s_gate.pending_outputs == 0U && s_gate.last_fault == reason);
#ifdef MOCK_REAL_PULSE_OUT
    assert(PulseOut_IsIdle());
    (void)cancels_before;
#else
    assert(mock.pulse_cancels > cancels_before);
#endif
    assert(EmitterPwm_IsEnabled() && AdcStream_IsRunning());
#ifdef MOCK_REAL_PULSE_OUT
    uint32_t attempts = s_pulse.scheduled;
#else
    uint32_t attempts = mock.pulse_pair_calls;
#endif
    Mock_AppFor(2000U);
#ifdef MOCK_REAL_PULSE_OUT
    assert(s_gate.mode == GATE_MODE_OFF && s_pulse.scheduled == attempts);
#else
    assert(s_gate.mode == GATE_MODE_OFF && mock.pulse_pair_calls == attempts);
#endif
}

static int BoundaryScenario(const char *name)
{
    if (!strcmp(name, "epoch_busy")) {
        StartScenario(GATE_MODE_SHADOW, 1111U);
        uint32_t low = TIM1->CNT;
        TIM1->CNT = 0U;
        assert(GateApp_SetEpoch(1112U) == BOARD_BUSY);
        assert(s_gate.epoch == 1111U && s_gate.detector_ready != 0U);
        TIM1->CNT = low;
        assert(GateApp_SetEpoch(1112U) == BOARD_OK);
        assert(s_gate.epoch == 1112U && s_gate.detector_ready == 0U);
        assert(GateApp_SetEpoch(1111U) == BOARD_INVALID);
        assert(s_gate.epoch == 1112U);
    } else if (!strcmp(name, "epoch_boundary") || !strcmp(name, "mode_boundary") ||
        !strcmp(name, "epoch_backlog") || !strcmp(name, "mode_backlog")) {
        StartScenario(GATE_MODE_SHADOW, 0U);
        bool epoch = !strcmp(name, "epoch_boundary") || !strcmp(name, "epoch_backlog");
        if (strstr(name, "backlog") != NULL) {
            /* 60ms硬件采样积压仍在8192环内；旧弹丸已经通过，但软件尚未消费。 */
            Mock_HardwareStep(60000U);
        } else {
            AwaitCandidate();
            assert(GateDetector_HasWork());
        }
        assert(GateApp_SetEpoch(epoch ? 321U : 322U) == BOARD_OK);
        assert(s_gate.detector_ready == 0U && !GateDetector_HasWork());
        assert(GateApp_RequestMode(GATE_MODE_ACTIVE, true) == BOARD_NOT_READY);
        Mock_AppFor(1000U);
        if (epoch) assert(s_shot_report.epoch == s_gate.epoch && s_gate.epoch == 321U);
        else assert(s_shot_report.epoch == s_gate.epoch && s_gate.epoch == 322U);
        assert(GateApp_RequestMode(GATE_MODE_ACTIVE, true) == BOARD_OK);
        assert(s_gate.detector_ready == 0U);
        Mock_AppFor(5000U);
#ifdef MOCK_REAL_PULSE_OUT
        assert(s_gate.confirmed_count == 0U && s_pulse.scheduled == 0U);
#else
        assert(s_gate.confirmed_count == 0U && mock.pulse_pair_calls == 0U);
#endif
        assert(s_gate.publish_queued == 0U && s_gate.sequence_counter == 0U);
        /* 边界之后的完整新事件仍可正常输出。 */
        mock.waveform_pos = 0U;
        Mock_AppFor(120000U);
#ifdef MOCK_REAL_PULSE_OUT
        assert(s_gate.confirmed_count == 1U);
        assert(s_gate.pulses_scheduled == 2U && s_pulse.completed == 2U);
        assert(s_pulse.arm_failed == 0U && s_pulse.stale == 0U && s_pulse.late == 0U);
#else
        assert(s_gate.confirmed_count == 1U && mock.pulse_pair_successes == 1U);
#endif
        if (epoch) assert(s_gate.last_sequence == 1U);
#ifdef MOCK_REAL_PULSE_OUT
        uint32_t leaves = s_gate.leave_count;
        assert(GateApp_RequestMode(GATE_MODE_SHADOW, true) == BOARD_OK);
        assert(s_gate.leave_count > leaves && s_gate.epoch == 0U && PulseOut_IsIdle());
#else
        uint32_t cancels = mock.pulse_cancels;
        assert(GateApp_RequestMode(GATE_MODE_SHADOW, true) == BOARD_OK);
        assert(mock.pulse_cancels > cancels && s_gate.epoch == 0U);
#endif
    } else if (!strcmp(name, "gap") || !strcmp(name, "read_drop")) {
        StartScenario(GATE_MODE_ACTIVE, 456U);
        mock.pulse_pair_busy = !strcmp(name, "read_drop") ? 1U : 0U;
        AwaitAttempt();
        uint32_t cancels = mock.pulse_cancels;
        if (!strcmp(name, "gap")) {
            uint16_t code = 2080U;
            GateApp_OnSamples(UINT64_C(123456789), s_adc.segment, 1U,
                              UINT64_C(123456999), &code);
            assert(s_gate.stream_losses == 1U);
        } else {
            ++s_adc.read_dropped;
            GateApp_Service(true);
            assert(s_gate.outputs_aborted == 1U && s_gate.publish_queued == 0U);
        }
        AssertFaultOff(GATE_FAULT_STREAM, cancels);
        assert(GateApp_SetEpoch(456U) == BOARD_INVALID); /* 旧会话不能在恢复时重新冒充新会话。 */
    } else if (!strcmp(name, "task_overflow") || !strcmp(name, "peak_overflow")) {
        StartScenario(GATE_MODE_ACTIVE, 789U);
        mock.waveform_active = false;
        GateDetector_Reset();
        if (!strcmp(name, "task_overflow")) {
            double zp = 0.0, up = 0.0;
            for (uint32_t i = 0U; i < 3000U; ++i) {
                double z = 0.0;
                for (uint32_t shot = 0U; shot < 5U; ++shot) {
                    double a = (double)i - (400.0 + 400.0 * shot);
                    z += 0.5 * (tanh(0.225 * a) - tanh(0.225 * (a - 115.0)));
                }
                double u = z - zp + exp(-0.001) * up;
                zp = z; up = u;
                waveform[i] = (uint16_t)lround(2048.0 - 660.0 * u);
            }
        } else {
            /* W16斜坡持续越限阻塞水位，W4反复越限填满待合并峰队列。 */
            for (uint32_t i = 0U; i < 3000U; ++i) {
                int32_t y = i < 300U ? 0 : i < 900U ? 4 * (int32_t)(i - 300U) : 2400;
                if (i >= 300U && i < 900U) y += ((i / 4U) & 1U) ? 100 : -100;
                waveform[i] = (uint16_t)(3500 - y);
            }
        }
        assert(GateDetector_OnSamples(s_adc.segment, 0U, waveform, 3000U));
        if (!strcmp(name, "task_overflow")) assert(GateDetector_Diagnostics()->task_overflow > 0U);
        else assert(GateDetector_Diagnostics()->peak_overflow > 0U);
        uint32_t cancels = mock.pulse_cancels;
        GateApp_Service(true);
        AssertFaultOff(GATE_FAULT_OVERFLOW, cancels);
        assert(s_gate.publish_queued == 0U && s_gate.sequence_counter == 0U);
        assert(GateApp_SetEpoch(789U) == BOARD_INVALID);
    } else {
        StartScenario(GATE_MODE_ACTIVE, 987U);
        if (!strcmp(name, "partial")) {
            mock.pulse_pair_result = BOARD_CONFLICT;
            mock.pulse_pair_forced_mask = 1U << PULSE_EXIT;
        } else {
            mock.pulse_pair_busy = !strcmp(name, "busy_limit") ? GATE_OUTPUT_MAX_ATTEMPTS + 2U : 3U;
        }
        AwaitAttempt();
        if (!strcmp(name, "cancel_pending")) {
            assert(s_gate.pending_outputs == 1U);
            assert(GateApp_RequestMode(GATE_MODE_OFF, true) == BOARD_OK);
            Mock_AppFor(2000U);
            assert(s_gate.outputs_aborted == 1U && s_gate.pending_outputs == 0U);
            assert(mock.pulse_pair_calls == 1U && s_gate.publish_queued == 0U);
        } else if (!strcmp(name, "busy_expired")) {
            assert(s_gate.pending_outputs == 1U && s_gate.publish_queued == 0U);
            Mock_DriverFor(35000U); /* ADC继续消费，仅暂停应用输出服务以越过原预约时刻。 */
            Mock_AppFor(1000U);
            assert(mock.pulse_pair_calls == 1U && mock.pulse_pair_successes == 0U);
            assert(s_gate.pulses_expired == 1U && s_gate.pulses_failed == 1U);
            assert(s_gate.publish_queued == 1U);
            assert(mock.shot_header_flags == (SHOT_CENTER_VALID | SHOT_EXIT_VALID));
        } else {
            if (strcmp(name, "partial"))
                assert(s_gate.pending_outputs == 1U && s_gate.publish_queued == 0U);
            Mock_AppFor(2000U);
            assert(s_gate.pending_outputs == 0U && s_gate.publish_queued == 1U);
            if (!strcmp(name, "busy_limit")) {
                assert(mock.pulse_pair_calls == GATE_OUTPUT_MAX_ATTEMPTS);
                assert(mock.pulse_pair_successes == 0U && s_gate.pulses_failed == 1U);
                assert(mock.shot_header_flags == (SHOT_CENTER_VALID | SHOT_EXIT_VALID));
            } else if (!strcmp(name, "partial")) {
                assert(mock.pulse_pair_calls == 1U && s_gate.pulses_scheduled == 1U);
                assert(s_gate.pulses_failed == 1U);
                assert(mock.shot_header_flags == (SHOT_CENTER_VALID | SHOT_EXIT_VALID | SHOT_EXIT_OUTPUT));
            } else {
                assert(!strcmp(name, "busy_retry"));
                assert(mock.pulse_pair_calls == 4U && mock.pulse_pair_successes == 1U);
                assert(s_gate.pulse_busy_retries == 3U && s_gate.pulses_failed == 0U);
                assert(s_gate.pulses_scheduled == 2U && s_gate.last_sequence == 1U);
                assert(mock.shot_header_flags == (SHOT_CENTER_VALID | SHOT_EXIT_VALID | SHOT_CENTER_OUTPUT | SHOT_EXIT_OUTPUT));
            }
        }
    }
    printf("PASS: GateApp boundary/output fault regression %s\n", name);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1) return BoundaryScenario(argv[1]);
    Mock_Init();
    mock.can_release = true;
    App_Init();
    Wait(APP_START_READY, 8000U);
    assert(s_app.measurement_ready == 0U);
    MakeWaveform(2080U, 5000U, 10000U);
    mock.waveform = waveform;
    mock.waveform_len = 10000U;
    mock.waveform_pos = 0U;
    mock.waveform_active = true;
    /* READY后自动SHADOW：预热完成，事件计数但不预约脉冲/不发正式帧。 */
    Mock_AppFor(15000U);
    assert(s_gate.mode == GATE_VERSION_DEFAULT_MODE);
    assert(GATE_VERSION_DEFAULT_MODE == GATE_MODE_SHADOW);
    assert(s_gate.detector_ready != 0U && s_gate.measurement_ready == 0U);
    assert(s_app.measurement_ready == 0U);
    Mock_AppFor(65000U); /* 越过波形内合成过球事件并完成分阶段精算 */
    assert(s_gate.confirmed_count >= 1U);
#ifdef MOCK_REAL_PULSE_OUT
    assert(s_pulse.scheduled == 0U);
#else
    assert(mock.pulse_pair_calls == 0U);
#endif
    assert(s_gate.publish_queued == 0U && s_gate.speed_frames_queued == 0U);
    assert(s_gate_event_count >= 1U);
    assert(GateApp_IsOccupying());
    /* SHADOW中禁止改参数包（必须显式OFF）。 */
    Command(APP_CMD_GATE_APPLY_PROFILE, 5U, BOARD_BUSY);

    /* OFF不关光/不停ADC，停止新事件并清空预约/epoch。 */
    Command(APP_CMD_GATE_MODE, 0U, BOARD_OK);
    assert(s_gate.mode == GATE_MODE_OFF && !GateApp_IsOccupying());
    assert(EmitterPwm_IsEnabled());
    assert(AdcStream_IsRunning());
    assert(s_gate.epoch == 0U && s_gate.detector_ready == 0U);
    uint32_t profile_generation = GateProfileStore_Generation();
    /* 暂存参数包：命令18只允许OFF原子应用，非法revision/CRC拒绝。 */
    gate_profile_t p;
    assert(GateProfile_Parse(g_gate_profile_builtin, GATE_PROFILE_SIZE, &p, NULL));
    p.profile_id = 5U;
    p.crc32 = GateProfile_Crc32(&p, GATE_PROFILE_CRC_OFFSET);
    s_gate_staging.profile = p;
    s_gate_staging.length = GATE_PROFILE_SIZE;
    s_gate_staging.revision = 5U;
    s_gate_staging.crc32 = p.crc32;
    s_gate_staging.magic = GATE_STAGING_MAGIC;
    Command(APP_CMD_GATE_APPLY_PROFILE, 4U, BOARD_INVALID);
    assert(GateProfileStore_Active()->profile_id == 1U);
    Command(APP_CMD_GATE_APPLY_PROFILE, 5U, BOARD_OK);
    assert(GateProfileStore_Active()->profile_id == 5U);
    assert(GateProfileStore_Source() == GATE_PROFILE_SOURCE_STAGING);
    assert(GateProfileStore_Generation() == profile_generation + 1U);
    assert(s_gatecal.profile_id == 5U && s_gatecal.source == GATE_PROFILE_SOURCE_STAGING);

    /* 重新显式SHADOW，基线预热后建立epoch，再显式切ACTIVE（历史合格）。 */
    mock.waveform_pos = 0U;
    Command(APP_CMD_GATE_MODE, 1U, BOARD_OK);
    Mock_AppFor(20000U); /* 2000个基线样本，仅预热不触发脉冲 */
    assert(s_gate.mode == GATE_MODE_SHADOW && s_gate.detector_ready != 0U);
    Command(APP_CMD_GATE_MODE, 2U, BOARD_NOT_READY); /* 无已确认epoch禁止ACTIVE */
    Command(APP_CMD_GATE_EPOCH, 100U, BOARD_OK);
    Mock_AppFor(1000U);
    assert(s_gate.epoch == 100U && s_shot_report.epoch == 100U && s_gate.detector_ready != 0U);
    Command(APP_CMD_GATE_MODE, 2U, BOARD_OK);
    Mock_AppFor(1000U);
    assert(s_gate.mode == GATE_MODE_ACTIVE && s_gate.measurement_ready != 0U);
    assert(s_app.measurement_ready != 0U);
    Command(APP_CMD_GATE_MODE, 2U, BOARD_OK); /* 同模式幂等 */
    Command(APP_CMD_GATE_EPOCH, 0U, BOARD_INVALID);
    /* ACTIVE中禁止改epoch；先切回SHADOW建立会话并退休旧epoch。 */
    Command(APP_CMD_GATE_MODE, 1U, BOARD_OK);
    Command(APP_CMD_GATE_EPOCH, 123U, BOARD_OK);
    assert(s_gate.epoch == 123U);
    Mock_AppFor(1000U); /* 新epoch要求重新预热后才允许SHADOW→ACTIVE。 */
    Command(APP_CMD_GATE_EPOCH, 123U, BOARD_OK); /* 同epoch幂等，不重置序号 */
    Command(APP_CMD_GATE_MODE, 2U, BOARD_OK);
    Mock_AppFor(1000U);
    assert(s_gate.mode == GATE_MODE_ACTIVE && s_gate.measurement_ready != 0U);
    uint32_t confirmed_before = s_gate.confirmed_count;
    uint32_t events_before = s_gate_event_count;
#ifdef MOCK_REAL_PULSE_OUT
    uint32_t pulse_before = s_pulse.completed;
    pulse_time_reference_t first_reference = PulseReference();
    Mock_AppFor(60000U); /* 波形推进到5000样本后的过球事件 */
    assert(s_gate.confirmed_count > confirmed_before);
    assert(s_gate_event_count > events_before);
    assert(s_gate.pulses_scheduled == 2U && s_pulse.completed >= pulse_before + 2U);
    assert(s_pulse.arm_failed == 0U && s_pulse.stale == 0U && s_pulse.late == 0U);
    assert(s_pulse.completed == s_pulse.risen);
    CheckEventEdges(&first_reference, 123U);
#else
    uint32_t pair_before = mock.pulse_pair_calls;
    Mock_AppFor(60000U); /* 波形推进到5000样本后的过球事件 */
    assert(s_gate.confirmed_count > confirmed_before);
    assert(s_gate_event_count > events_before);
    assert(mock.pulse_pair_calls > pair_before);
    assert(mock.pulse_pair_mask == 3U);
    assert(mock.pulse_pair_exit > mock.pulse_pair_center);
    assert(mock.pulse_pair_exit - mock.pulse_pair_center > 35U &&
           mock.pulse_pair_exit - mock.pulse_pair_center < 90U);
#endif
    assert(s_gate.last_sequence == 1U); /* 新epoch从1开始 */
    assert(s_shot_report.epoch == s_gate.epoch && s_gate.epoch == 123U);
    assert(mock.shot_header_count > 0U && mock.shot_header_epoch == s_gate.epoch);
    assert(s_gate.publish_queued >= 1U);
    assert(s_gate.speed_frames_queued >= 1U);
    assert(s_gate.speed_invalid_events >= 1U); /* 暂定参数包速度标为0xFFFF */
    /* ACTIVE测量中就绪门控保留：命令15/16维护入口BUSY。 */
    uint32_t hp_job = 0U;
    assert(App_HighpassRequest(true, 1U, &hp_job) == BOARD_BUSY);
    Command(APP_CMD_SAVE_CAL, 1U, BOARD_BUSY);
    /* 切回OFF取消预约/退休epoch；测量就绪复位。 */
    Command(APP_CMD_GATE_MODE, 0U, BOARD_OK);
    Mock_AppStep(5U);
    assert(s_gate.mode == GATE_MODE_OFF && s_gate.epoch == 0U);
    assert(s_gate.measurement_ready == 0U && s_app.measurement_ready == 0U);

    /* 命令19：不要求τ有效，保存当前有效GateProfile为schema3参数包并完整恢复，检测保持OFF。 */
    mock.waveform_active = false;
    Mock_AppStep(5U);
#ifdef MOCK_REAL_PULSE_OUT
    uint32_t segment_before_save = s_adc.segment;
#endif
    Command(APP_CMD_GATE_SAVE_PROFILE, 0U, BOARD_INVALID);
    uint32_t saves_before = s_store.saves;
    Command(APP_CMD_GATE_SAVE_PROFILE, 1U, BOARD_OK);
    assert(s_app.calibration_active != 0U);
    Wait(APP_START_READY, 8000U);
    assert(s_store.saves == saves_before + 1U || s_store.sequence == 1U);
    assert(s_gatecal.stored_profile_valid != 0U);
    assert(s_gatecal.stored_optical_valid == 0U); /* 无有效τ块，明确不伪造 */
    assert(s_gatecal.source == GATE_PROFILE_SOURCE_FLASH);
    assert(GateProfileStore_Active()->profile_id == 5U);
    assert(s_gate.mode == GATE_MODE_OFF); /* SAVE恢复后不自动开启检测 */
    assert(s_app.measurement_ready == 0U);
    gate_package_t saved_pkg;
    uint32_t saved_len = 0U;
    CalStore_Init();
    assert(CalStore_LoadPayload(&saved_pkg, sizeof(saved_pkg), &saved_len, NULL));
    assert(saved_len == sizeof(saved_pkg) && GatePackage_Validate(&saved_pkg));
    assert((saved_pkg.flags & GATE_PACKAGE_FLAGS_PROFILE) != 0U);
    assert((saved_pkg.flags & GATE_PACKAGE_FLAGS_OPTICAL) == 0U);
    assert(saved_pkg.profile.profile_id == 5U);
#ifdef MOCK_REAL_PULSE_OUT
    /* 停流维护恢复后为全新采样段（新基数/新代次）；重新检测仍按段内比较输出并完成。 */
    assert(s_adc.segment != segment_before_save);
    uint32_t completed_before = s_pulse.completed;
    mock.waveform_pos = 0U;
    mock.waveform_active = true;
    Command(APP_CMD_GATE_MODE, 1U, BOARD_OK);
    Mock_AppFor(20000U);
    Command(APP_CMD_GATE_EPOCH, 0x777U, BOARD_OK);
    Mock_AppFor(1000U);
    Command(APP_CMD_GATE_MODE, 2U, BOARD_OK);
    pulse_time_reference_t restored_reference = PulseReference();
    Mock_AppFor(120000U);
    assert(s_gate.confirmed_count >= 2U);
    assert(s_pulse.completed >= completed_before + 2U);
    assert(s_pulse.arm_failed == 0U && s_pulse.stale == 0U && s_pulse.late == 0U);
    CheckEventEdges(&restored_reference, 0x777U);
    printf("PASS: GateApp auto SHADOW no outputs, OFF maintenance, staging apply, epoch/ACTIVE pulse pair+speed frame publication, profile-only schema3 SAVE, new-segment recovery pulse completion\n");
#else
    printf("PASS: GateApp auto SHADOW no outputs, OFF maintenance, staging apply, epoch/ACTIVE pulse pair+speed frame publication, profile-only schema3 SAVE and recovery OFF\n");
#endif
    return 0;
}
