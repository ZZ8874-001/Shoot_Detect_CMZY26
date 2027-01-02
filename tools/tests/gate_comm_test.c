#include "mock_runtime.h"
#include "mock_flash.h"
#include "main_app.h"
#include "gate_app.h"
#include "gate_marker.h"
#include "cal_control.h"
#include "can_raw.h"
#include "shot_report.h"
#include "pulse_out.h"
#include "sample_clock.h"
#include "adc_stream.h"
#include "emitter_pwm.h"
#include "power_monitor.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint16_t can_seq = 1U;

static void WaitStage(app_startup_stage_t stage, uint32_t ms)
{
    uint32_t started = HAL_GetTick();
    while (HAL_GetTick() - started < ms) {
        Mock_AppStep(s_app.startup_stage >= APP_START_HP_OFF ? 100U : 5U);
        if (s_app.startup_stage == (uint32_t)stage) return;
    }
    fprintf(stderr, "wanted=%u got=%u faults=%x cal=%u/%u\n",
            (unsigned)stage, (unsigned)s_app.startup_stage, (unsigned)s_app.faults,
            (unsigned)s_cal.status, (unsigned)s_cal.reason);
    assert(false);
}

static void WaitMode(uint32_t mode, uint32_t us)
{
    for (uint32_t i = 0U; i < us / 20U; ++i) {
        if (s_gate.mode == mode) return;
        Mock_AppStep(20U);
    }
    assert(s_gate.mode == mode);
}

static uint8_t CanRequest(uint8_t op, uint32_t arg, uint32_t *value)
{
    uint8_t data[8];
    uint16_t seq = can_seq++;
    data[0] = 2U; data[1] = op;
    data[2] = (uint8_t)(seq >> 8U); data[3] = (uint8_t)seq;
    data[4] = (uint8_t)(arg >> 24U); data[5] = (uint8_t)(arg >> 16U);
    data[6] = (uint8_t)(arg >> 8U); data[7] = (uint8_t)arg;
    if (can_seq == 0U) can_seq = 1U;
    Mock_CanResetTx();
    Mock_CanRxInject(CAL_CONTROL_REQUEST_ID, data);
    for (uint32_t i = 0U; i < 5000U; ++i) {
        Mock_AppStep(20U);
        if (mock.can_tx_id == CAL_CONTROL_REPLY_ID &&
            mock.can_tx_data[0] == (uint8_t)(seq >> 8U) &&
            mock.can_tx_data[1] == (uint8_t)seq &&
            mock.can_tx_data[2] == op) {
            uint8_t result = mock.can_tx_data[3];
            if (value != NULL) {
                *value = ((uint32_t)mock.can_tx_data[4] << 24U) |
                         ((uint32_t)mock.can_tx_data[5] << 16U) |
                         ((uint32_t)mock.can_tx_data[6] << 8U) |
                         (uint32_t)mock.can_tx_data[7];
            }
            Mock_AppStep(20U);
            return result;
        }
    }
    assert(false);
    return 0xFFU;
}

static uint32_t ReadField(uint32_t point, uint32_t field)
{
    uint32_t value = 0U;
    assert(CanRequest(CAL_CONTROL_MARKER_READ, (point << GATE_MARKER_READ_POINT_SHIFT) | field, &value) == 0U);
    return value;
}

static uint32_t ArmArgument(uint32_t point, uint32_t lead, uint32_t mask)
{
    return (point & GATE_MARKER_ARM_POINT_MASK) |
           ((lead & GATE_MARKER_ARM_LEAD_MASK) << GATE_MARKER_ARM_LEAD_SHIFT) |
           ((mask & 0xFFU) << GATE_MARKER_ARM_CHANNEL_SHIFT);
}

int main(void)
{
    uint32_t value = 0U;
    Mock_Init();
    mock.can_release = true;
    App_Init();
    WaitStage(APP_START_READY, 8000U);
    WaitMode(GATE_MODE_SHADOW, 20000U);
    assert(GATE_VERSION_DEFAULT_MODE == GATE_MODE_SHADOW && s_gate.epoch == 0U);
    assert(CanRaw_IsReady() && s_app.measurement_ready == 0U);

    /* D1固定联合向量：OFF→SHADOW(0x35建epoch)→核对0x001/0x002→ACTIVE等0x005。 */
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_ACTIVE, &value) == 5U); /* 无会话禁止ACTIVE */
    assert(s_gate.mode == GATE_MODE_SHADOW);
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_OFF, &value) == 0U && value == GATE_MODE_OFF);
    assert(s_gate.mode == GATE_MODE_OFF && EmitterPwm_IsEnabled() && AdcStream_IsRunning());
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_OFF, &value) == 0U); /* 重复相同命令幂等 */
    assert(CanRequest(CAL_CONTROL_SET_EPOCH, 0U, &value) == 3U); /* 0x35 arg0非法 */
    assert(CanRequest(CAL_CONTROL_SET_EPOCH, 77U, &value) == 0U && value == 77U);
    assert(ReadField(0U, GATE_MARKER_FIELD_STATE) == 0U); /* 无标记任务 */
    assert(CanRequest(CAL_CONTROL_GATE_READ, 0x001U, &value) == 0U && value == 77U);
    assert(CanRequest(CAL_CONTROL_GATE_READ, 0x002U, &value) == 0U && value == 0U);
    assert(CanRequest(CAL_CONTROL_GATE_READ, 0x005U, &value) == 0U && value == 0U);
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_SHADOW, &value) == 0U);
    Mock_AppFor(2000U);
    assert(CanRequest(CAL_CONTROL_GATE_READ, 0x001U, &value) == 0U && value == 77U);
    assert(CanRequest(CAL_CONTROL_GATE_READ, 0x002U, &value) == 0U && value == 1U);
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_ACTIVE, &value) == 0U);
    Mock_AppFor(2000U);
    assert(CanRequest(CAL_CONTROL_GATE_READ, 0x005U, &value) == 0U && value == 1U);
    assert(s_gate.mode == GATE_MODE_ACTIVE && s_gate.epoch == 77U && s_shot_report.epoch == 77U);
    assert(s_gate.measurement_ready == 1U && s_app.measurement_ready == 1U);
    /* 重复相同ACTIVE保持幂等；ACTIVE中旧请求迟到改epoch返回BUSY且会话不变。 */
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_ACTIVE, &value) == 0U);
    assert(s_gate.epoch == 77U);
    assert(CanRequest(CAL_CONTROL_SET_EPOCH, 78U, &value) == 4U);
    assert(s_gate.epoch == 77U && s_shot_report.epoch == 77U);
    /* 会话淘汰：OFF退休77，新epoch78可建，旧77拒绝复用。 */
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_OFF, &value) == 0U);
    assert(s_gate.mode == GATE_MODE_OFF && s_gate.epoch == 0U && s_shot_report.epoch == 0U);
    assert(CanRequest(CAL_CONTROL_SET_EPOCH, 77U, &value) == 3U);
    assert(CanRequest(CAL_CONTROL_SET_EPOCH, 78U, &value) == 0U &&
           s_gate.epoch == 78U && s_shot_report.epoch == 78U);
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_OFF, &value) == 0U); /* 清回OFF无会话 */
    assert(s_gate.epoch == 0U && s_shot_report.epoch == 0U);
    Mock_AppFor(200U);
    assert(EmitterPwm_IsEnabled() && AdcStream_IsRunning() && s_gate.mode == GATE_MODE_OFF);

    /* D2：常亮正常时基按需标记——能力、准备、属性读数、双线/单线布防、去重与在途约束。 */
    uint32_t segment = s_adc.segment;
    uint32_t config_gen = s_app.config_generation;
    uint32_t clock_gen = SampleClock_Generation();
    uint32_t formal_seq = s_gate.sequence_counter;
    uint32_t formal_publish = s_gate.publish_queued;
    uint32_t headers_before = mock.shot_header_count;
    uint32_t stream_errors = s_adc.overruns + s_adc.dma_errors + s_adc.clock_errors + s_adc.read_dropped;
    assert(CanRequest(CAL_CONTROL_MARKER_CAPABILITY, 0U, &value) == 0U);
    assert(value == GATE_MARKER_CAPABILITIES);
    assert(CanRequest(CAL_CONTROL_MARKER_PREPARE, 1234U, &value) == 0U && value == segment);
    assert(s_marker.state == GATE_MARKER_STATE_PREPARED && s_marker.task_id == 1234U);
    assert(CanRequest(CAL_CONTROL_MARKER_PREPARE, 1234U, &value) == 0U && value == segment);
    assert(s_marker.prepare_requests == 1U && s_marker.state == GATE_MARKER_STATE_PREPARED);
    assert(ReadField(0U, GATE_MARKER_FIELD_TASK_ID) == 1234U);
    assert(ReadField(0U, GATE_MARKER_FIELD_SOURCE_SEGMENT) == segment);
    assert(ReadField(0U, GATE_MARKER_FIELD_CONFIG_GENERATION) == config_gen);
    assert(ReadField(0U, GATE_MARKER_FIELD_CLOCK_GENERATION) == clock_gen);
    assert(ReadField(0U, GATE_MARKER_FIELD_STATE) == GATE_MARKER_STATE_PREPARED);
    assert(ReadField(0U, GATE_MARKER_FIELD_BOUND_EPOCH) == 0U);
    assert(ReadField(0U, GATE_MARKER_FIELD_START_EPOCH) == 0U);
    assert(ReadField(0U, GATE_MARKER_FIELD_POINT_COUNT) == 0U);
    assert(ReadField(0U, GATE_MARKER_FIELD_QUALIFICATION) == 7U); /* 供电+时钟+常亮 */
    /* 标记期间禁止并行模式切换/建会话/诊断/光学校准/Flash保存。 */
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_ACTIVE, &value) == 4U);
    assert(s_gate.mode == GATE_MODE_OFF);
    assert(CanRequest(CAL_CONTROL_SET_EPOCH, 0x1234U, &value) == 4U);
    assert(s_gate.epoch == 0U && s_shot_report.epoch == 0U);
    uint32_t job = 0U;
    assert(App_HighpassRequest(true, 1U, &job) == BOARD_BUSY);
    assert(App_CalibrationSave(1U) == BOARD_BUSY);
    /* 双线ARM：lead=500 tick，中心PA9+离开PA8同整数目标。 */
    uint32_t before_scheduled = s_pulse.scheduled;
    uint32_t before_completed = s_pulse.completed;
    sample_clock_snapshot_t marker_reference;
    assert(SampleClock_CaptureSnapshot(&marker_reference, NULL, NULL) == BOARD_OK);
    uint64_t marker_us = mock.microseconds - mock.microseconds % BOARD_TICK_US;
    assert(marker_reference.base != 0U && s_adc.segment >= 2U);
    uint32_t arm0 = ArmArgument(0U, 500U, GATE_MARKER_CHANNEL_EXIT | GATE_MARKER_CHANNEL_CENTER);
    assert(CanRequest(CAL_CONTROL_MARKER_ARM, arm0, &value) == 0U);
    assert(value == GATE_MARKER_OUTCOME_SCHEDULED);
    assert(s_pulse.scheduled == before_scheduled + 2U);
    assert(s_marker.scheduled == 1U && s_marker.marker_seq == 1U && s_marker.point_count == 1U);
    assert(ReadField(0U, GATE_MARKER_FIELD_MARKER_SEQ) == 1U);
    assert(ReadField(0U, GATE_MARKER_FIELD_REQUEST_MASK) == 3U);
    assert(ReadField(0U, GATE_MARKER_FIELD_SCHEDULED_MASK) == 3U);
    assert(ReadField(0U, GATE_MARKER_FIELD_OUTCOME) == GATE_MARKER_OUTCOME_SCHEDULED);
    assert(ReadField(0U, GATE_MARKER_FIELD_SCHEDULE_RESULT) == (uint32_t)BOARD_OK);
    assert(ReadField(0U, GATE_MARKER_FIELD_ARM_ARGUMENT) == arm0);
    assert(ReadField(0U, GATE_MARKER_FIELD_POINT_COUNT) == 1U);
    uint64_t target_lo = ReadField(0U, GATE_MARKER_FIELD_TARGET_Q8_LOW);
    uint64_t target_hi = ReadField(0U, GATE_MARKER_FIELD_TARGET_Q8_HIGH);
    uint64_t target_q8 = target_lo | (target_hi << 32U);
    assert(target_q8 == ((uint64_t)ReadField(0U, GATE_MARKER_FIELD_TARGET_TICK_LOW) << 8U));
    assert(target_q8 == s_marker.last_target_q8 && (target_q8 & 0xFFULL) == 0U);
    /* 重复同点同参数返回同一结局且不再发脉冲；不同参数冲突。 */
    assert(CanRequest(CAL_CONTROL_MARKER_ARM, arm0, &value) == 0U && value == GATE_MARKER_OUTCOME_SCHEDULED);
    assert(s_pulse.scheduled == before_scheduled + 2U && s_marker.duplicate_arms == 1U);
    assert(CanRequest(CAL_CONTROL_MARKER_ARM, ArmArgument(0U, 600U, 3U), &value) == 7U);
    /* 在途脉冲未完成时下一组被BOARD_BUSY推迟，不消耗标记号/点结果。 */
    uint32_t arm1 = ArmArgument(1U, 500U, 3U);
    assert(CanRequest(CAL_CONTROL_MARKER_ARM, arm1, &value) == 4U);
    assert(s_marker.busy == 1U);
    assert(CanRequest(CAL_CONTROL_MARKER_ARM, arm1, &value) == 4U); /* 新序号仍BUSY，不缓存状态 */
    assert(CanRequest(CAL_CONTROL_MARKER_READ, (1U << GATE_MARKER_READ_POINT_SHIFT) | GATE_MARKER_FIELD_OUTCOME, &value) == 5U);
    Mock_AppFor(8000U); /* 越过5 ms目标并完成双路比较 */
    assert(s_pulse.completed == before_completed + 2U && PulseOut_IsIdle());
    /* 读取0x43返回的全局Q8，独立换算为墙上时间核验两条模拟GPIO。 */
    uint64_t expected_marker_us = marker_us + ((target_q8 >> 8U) - marker_reference.ticks) * BOARD_TICK_US;
    for(uint32_t ch=0U;ch<BOARD_PULSE_CHANNELS;++ch) {
        assert(mock.pulse_rises[ch] == 1U && mock.pulse_falls[ch] == 1U);
        assert(mock.pulse_rise_us[ch] == expected_marker_us);
        assert(mock.pulse_fall_us[ch] - mock.pulse_rise_us[ch] == 50U);
    }
    assert(CanRequest(CAL_CONTROL_MARKER_ARM, arm1, &value) == 0U && value == GATE_MARKER_OUTCOME_SCHEDULED);
    assert(s_marker.point_count == 2U && ReadField(1U, GATE_MARKER_FIELD_MARKER_SEQ) == 2U);
    Mock_AppFor(8000U);
    /* 单线中心模式：只预约PA9(中心)，掩码bit1。 */
    uint32_t scheduled_before_single = s_pulse.scheduled;
    uint32_t arm16 = ArmArgument(16U, 800U, GATE_MARKER_CHANNEL_CENTER);
    assert(CanRequest(CAL_CONTROL_MARKER_ARM, arm16, &value) == 0U && value == GATE_MARKER_OUTCOME_SCHEDULED);
    assert(s_pulse.scheduled == scheduled_before_single + 1U);
    assert(ReadField(16U, GATE_MARKER_FIELD_REQUEST_MASK) == GATE_MARKER_CHANNEL_CENTER);
    assert(ReadField(16U, GATE_MARKER_FIELD_SCHEDULED_MASK) == GATE_MARKER_CHANNEL_CENTER);
    assert(ReadField(16U, GATE_MARKER_FIELD_MARKER_SEQ) == 3U);
    Mock_AppFor(10000U);
    assert(PulseOut_IsIdle());
    /* 标记未消耗正式序号、未发0x523头帧、保持常亮连续采样且无新增流错误。 */
    assert(s_gate.sequence_counter == formal_seq && s_gate.publish_queued == formal_publish);
    assert(mock.shot_header_count == headers_before);
    assert(EmitterPwm_IsEnabled() && AdcStream_IsRunning() && s_gate.mode == GATE_MODE_OFF);
    assert(s_adc.segment == segment && s_app.config_generation == config_gen &&
           SampleClock_Generation() == clock_gen);
    assert(s_adc.overruns + s_adc.dma_errors + s_adc.clock_errors + s_adc.read_dropped == stream_errors);
    /* 在途脉冲期间切SHADOW被BUSY阻止；脉冲结束后允许并进入等待绑定。 */
    uint32_t arm2 = ArmArgument(2U, 1500U, GATE_MARKER_CHANNEL_CENTER);
    assert(CanRequest(CAL_CONTROL_MARKER_ARM, arm2, &value) == 0U && value == GATE_MARKER_OUTCOME_SCHEDULED);
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_SHADOW, &value) == 4U);
    assert(s_gate.mode == GATE_MODE_OFF);
    Mock_AppFor(16000U);
    assert(PulseOut_IsIdle());
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_SHADOW, &value) == 0U);
    assert(s_gate.mode == GATE_MODE_SHADOW && s_marker.state == GATE_MARKER_STATE_AWAIT_BIND);
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_ACTIVE, &value) == 4U); /* 绑定前禁止ACTIVE */
    assert(CanRequest(CAL_CONTROL_SET_EPOCH, 0xAA55U, &value) == 0U);
    Mock_AppFor(2000U);
    assert(CanRequest(CAL_CONTROL_GATE_READ, 0x002U, &value) == 0U && value == 1U);
    assert(ReadField(0U, GATE_MARKER_FIELD_STATE) == GATE_MARKER_STATE_AWAIT_BIND);
    /* 绑定要求 segment/config/clock 未变且会话epoch已确认。 */
    assert(CanRequest(CAL_CONTROL_MARKER_BIND, 0xAA55U, &value) == 0U && value == 0xAA55U);
    assert(s_marker.state == GATE_MARKER_STATE_BOUND && s_marker.bound_epoch == 0xAA55U);
    assert(ReadField(0U, GATE_MARKER_FIELD_STATE) == GATE_MARKER_STATE_BOUND);
    assert(ReadField(0U, GATE_MARKER_FIELD_BOUND_EPOCH) == 0xAA55U);
    assert(s_adc.segment == segment && s_app.config_generation == config_gen &&
           SampleClock_Generation() == clock_gen);
    /* 绑定后按主机顺序可切ACTIVE；退出会话(STOP/OFF)退休标记。 */
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_ACTIVE, &value) == 0U);
    Mock_AppFor(2000U);
    assert(CanRequest(CAL_CONTROL_GATE_READ, 0x005U, &value) == 0U && value == 1U);
    assert(s_gate.epoch == 0xAA55U && s_shot_report.epoch == 0xAA55U);
    assert(CanRequest(CAL_CONTROL_SET_MODE, GATE_MODE_OFF, &value) == 0U);
    assert(s_marker.state == GATE_MARKER_STATE_INVALIDATED && s_marker.bound_epoch == 0U);
    assert(s_marker.invalid_reason == GATE_MARKER_INVALID_GATE_LEAVE);
    Mock_AppFor(200U);
    /* 取消路径：取消后在途状态作废、后续ARM过期、不产生正式输出。 */
    assert(CanRequest(CAL_CONTROL_MARKER_PREPARE, 2222U, &value) == 0U);
    Mock_AppFor(100U);
    assert(CanRequest(CAL_CONTROL_MARKER_CANCEL, 2222U, &value) == 0U &&
           value == GATE_MARKER_INVALID_CANCELLED);
    assert(s_marker.state == GATE_MARKER_STATE_INVALIDATED && s_marker.cancels == 1U);
    assert(CanRequest(CAL_CONTROL_MARKER_ARM, ArmArgument(0U, 500U, 3U), &value) == 6U);
    assert(CanRequest(CAL_CONTROL_MARKER_CANCEL, 2222U, &value) == 0U &&
           value == GATE_MARKER_INVALID_CANCELLED);
    /* 超时：准备后未在期限内有界完成，任务自动作废（无周期脉冲）。 */
    assert(CanRequest(CAL_CONTROL_MARKER_PREPARE, 4444U, &value) == 0U);
    assert(s_marker.state == GATE_MARKER_STATE_PREPARED);
    for (uint32_t i = 0U; i < 52000U && s_marker.state == GATE_MARKER_STATE_PREPARED; ++i)
        Mock_AppStep(100U);
    assert(s_marker.state == GATE_MARKER_STATE_INVALIDATED);
    assert(s_marker.invalid_reason == GATE_MARKER_INVALID_TIMEOUT && s_marker.timeouts == 1U);
    assert(s_marker.scheduled == 4U && s_pulse.scheduled > 0U); /* 未自动追加周期脉冲 */
    Mock_AppFor(200U);
    /* 条件变更作废：准备后关闭发射/失光资格，标记失效。 */
    assert(CanRequest(CAL_CONTROL_MARKER_PREPARE, 3333U, &value) == 0U);
    assert(s_marker.state == GATE_MARKER_STATE_PREPARED);
    s_app.command = APP_CMD_EMITTER_DISABLE;
    Mock_AppStep(5U);
    assert(s_app.command_result == BOARD_OK);
    Mock_AppFor(500U);
    assert(s_marker.state == GATE_MARKER_STATE_INVALIDATED);
    assert(s_marker.invalid_reason == GATE_MARKER_INVALID_CONDITION);
    assert(mock.shot_header_count == headers_before);
    printf("PASS: D1 v2 session vectors and D2 normal-timebase marker/clock-sync protocol\n");
    return 0;
}
