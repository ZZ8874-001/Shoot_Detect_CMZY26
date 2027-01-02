#include "shot_report.h"
#include "sample_clock.h"
#include "pulse_out.h"
#include "main_app.h"
#include "emitter_pwm.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

volatile main_app_metrics_t s_app;
volatile emitter_pwm_metrics_t s_emitter;
static bool idle = true, pulse_idle = true;
static uint32_t now_ms, sent, pulse_count;
static uint64_t pulse_target[2];
static can_raw_frame_t last_frame;

uint32_t HAL_GetTick(void) { return now_ms; }
bool CanRaw_IsReady(void) { return true; }
bool CanRaw_TxIdle(void) { return idle; }
board_result_t CanRaw_Send(const can_raw_frame_t *frame)
{
    assert(idle);
    last_frame = *frame;
    ++sent;
    idle = false;
    return BOARD_OK;
}
bool PulseOut_IsIdle(void) { return pulse_idle; }
void PulseOut_CancelAll(void) { pulse_count = 0U; }
board_result_t PulseOut_Schedule(pulse_channel_t channel, uint64_t target)
{
    pulse_target[channel] = target;
    ++pulse_count;
    return BOARD_OK;
}
board_result_t SampleClock_Capture(uint64_t *ticks, const volatile uint32_t *progress, uint32_t *value)
{
    (void)progress; (void)value;
    *ticks = 10000U;
    return BOARD_OK;
}
static void Drain(void)
{
    uint32_t i;
    for (i = 0U; i < 100U; ++i) { ShotReport_Service(); idle = true; }
}
static uint32_t probe_hook_calls;
static board_result_t ProbeReject(uint32_t epoch)
{
    (void)epoch; ++probe_hook_calls; return BOARD_BUSY;
}
static board_result_t ProbeAccept(uint32_t epoch)
{
    ++probe_hook_calls; return ShotReport_BeginEpoch(epoch);
}
int main(void)
{
    shot_event_t event = {.epoch = 42U, .sequence = 1U, .flags = 15U,
                          .time_q8 = {2560000U, 2560100U, 2700000U, 2700100U}};
    can_raw_frame_t probe = {.id = SHOT_PROBE_ID, .dlc = 8U,
                            .data = {SHOT_WIRE_VERSION, SHOT_PROBE_OPCODE, 0U, 99U, 0U, 0U, 0U, 42U}};
    uint32_t i;
    idle = false;
    assert(ShotReport_BeginEpoch(42U) == BOARD_BUSY);
    idle = true;
    assert(ShotReport_BeginEpoch(42U) == BOARD_OK);
    ShotReport_SetContext(1U, 1U);
    for (i = 0U; i < 8U; ++i) { event.sequence = (uint16_t)i; assert(ShotReport_Publish(&event) == BOARD_OK); }
    assert(ShotReport_Publish(&event) == BOARD_FULL);
    Drain();
    assert(sent == 40U && s_shot_report.reported == 8U && s_shot_report.dropped == 1U);
    s_app.hardware_ready = 1U;
    assert(ShotReport_OnCan(&probe) && pulse_count == 0U);
    s_app.startup_stage=APP_START_RAW;
    s_app.calibration_active = 1U;
    assert(ShotReport_OnCan(&probe) && pulse_count == 0U);
    s_app.calibration_active = 0U;
    s_app.measurement_ready = 1U;
    assert(ShotReport_OnCan(&probe) && pulse_count == 0U);
    s_app.measurement_ready = 0U;
    s_emitter.enabled = 1U;
    assert(ShotReport_OnCan(&probe) && pulse_count == 0U);
    s_emitter.enabled = 0U;
    assert(ShotReport_OnCan(&probe) && pulse_count == 2U);
    assert(pulse_target[0] == 11000U && pulse_target[1] == 11000U);
    Drain();
    assert(sent == 45U && last_frame.id == SHOT_FRAME_BASE + 4U);
    assert(ShotReport_OnCan(&probe) && pulse_count == 2U); /* Duplicate command is idempotent. */
    assert(ShotReport_Publish(&event) == BOARD_OK);
    ShotReport_Service(); idle = true;
    now_ms += 101U;
    ShotReport_Service();
    assert(s_shot_report.aborted == 1U);
    ShotReport_SetContext(2U, 1U);
    assert(s_shot_report.epoch == 0U && ShotReport_Publish(&event) == BOARD_INVALID);
    assert(ShotReport_BeginEpoch(42U) == BOARD_INVALID);
    assert(ShotReport_BeginEpoch(43U) == BOARD_OK);
    /* 旧0x20探测不得绕过GateApp自行换代：无hook/拒绝hook均不得脉冲或改epoch。 */
    pulse_count = 0U;
    probe.data[2] = 0U; probe.data[3] = 100U; probe.data[7] = 44U;
    ShotReport_SetEpochRequester(NULL);
    assert(ShotReport_OnCan(&probe) == true);
    assert(pulse_count == 0U && s_shot_report.epoch == 43U);
    ShotReport_SetEpochRequester(ProbeReject);
    assert(ShotReport_OnCan(&probe) == true);
    assert(pulse_count == 0U && s_shot_report.epoch == 43U && probe_hook_calls == 1U);
    ShotReport_SetEpochRequester(ProbeAccept);
    assert(ShotReport_OnCan(&probe) == true);
    assert(pulse_count == 2U && s_shot_report.epoch == 44U && probe_hook_calls == 2U);
    ShotReport_SetEpochRequester(NULL);
    Drain();
    /* 维护总截止：TX一直忙时也必须从首次服务开始计时并放弃事件。 */
    shot_event_t ev2 = event; ev2.epoch = 44U; ev2.sequence = 1U;
    uint32_t aborted_before = s_shot_report.aborted;
    assert(ShotReport_Publish(&ev2) == BOARD_OK);
    idle = false;
    ShotReport_Service();
    now_ms += 101U;
    ShotReport_Service();
    assert(s_shot_report.aborted == aborted_before + 1U && ShotReport_IsIdle());
    /* 已发五帧但硬件排空一直不结束：同一总截止同样生效。 */
    shot_event_t ev3 = event; ev3.epoch = 44U; ev3.sequence = 2U;
    aborted_before = s_shot_report.aborted;
    uint32_t reported_before = s_shot_report.reported;
    assert(ShotReport_Publish(&ev3) == BOARD_OK);
    for (i = 0U; i < 5U; ++i) { idle = true; ShotReport_Service(); }
    assert(s_shot_report.reported == reported_before);
    now_ms += 101U;
    ShotReport_Service();
    assert(s_shot_report.aborted == aborted_before + 1U && ShotReport_IsIdle());
    puts("PASS shot reporter: bounded queue, drain before reuse, session guard, probes without bypass, total TX deadline, stale abort");
    return 0;
}
