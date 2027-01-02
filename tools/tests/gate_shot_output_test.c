#include "shot_report.h"
#include "sample_clock.h"
#include "pulse_out.h"
#include "gate_event_policy.h"
#include "main_app.h"
#include "emitter_pwm.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

volatile main_app_metrics_t s_app;
volatile emitter_pwm_metrics_t s_emitter;
static bool idle = true;
static uint32_t now_ms;
static can_raw_frame_t frames[64];
static uint32_t frame_count;
static can_raw_frame_t last_frame;

uint32_t HAL_GetTick(void) { return now_ms; }
bool CanRaw_IsReady(void) { return true; }
bool CanRaw_TxIdle(void) { return idle; }
board_result_t CanRaw_Send(const can_raw_frame_t *frame)
{
    assert(idle);
    last_frame = *frame;
    if (frame_count < 64U) frames[frame_count] = *frame;
    ++frame_count;
    idle = false;
    return BOARD_OK;
}
bool PulseOut_IsIdle(void) { return true; }
void PulseOut_CancelAll(void) { }
board_result_t PulseOut_Schedule(pulse_channel_t channel, uint64_t target)
{ (void)channel; (void)target; return BOARD_OK; }
board_result_t SampleClock_Capture(uint64_t *ticks, const volatile uint32_t *progress, uint32_t *value)
{ (void)progress; (void)value; *ticks = 10000U; return BOARD_OK; }

static void Drain(void)
{
    for (uint32_t i = 0U; i < 300U; ++i) {
        ShotReport_Service();
        idle = true;
    }
}

static shot_event_t Event(uint32_t epoch, uint16_t seq)
{
    shot_event_t e;
    memset(&e, 0, sizeof(e));
    e.epoch = epoch;
    e.sequence = seq;
    e.flags = SHOT_CENTER_VALID | SHOT_EXIT_VALID | SHOT_CENTER_OUTPUT | SHOT_EXIT_OUTPUT;
    e.time_q8[0] = 100000000ULL + seq * 1000000ULL;
    e.time_q8[1] = e.time_q8[0] + 11500ULL;
    e.time_q8[2] = e.time_q8[0] + 768000ULL;
    e.time_q8[3] = e.time_q8[1] + 768000ULL;
    return e;
}

int main(void)
{
    /* 固定联合字节向量：0x523…0x527五帧大端与0x528速度帧。 */
    {
        shot_event_t v = {.epoch = 0x01020304U, .sequence = 0x0102U, .flags = 0x0FU,
                          .time_q8 = {0x000001000000ULL, 0x000001000200ULL,
                                      0x0000010BB800ULL, 0x0000010BBA00ULL}};
        static const uint8_t expected[5][8] = {
            {0x01U, 0x02U, 0x01U, 0x02U, 0x03U, 0x04U, 0x02U, 0x0FU},
            {0x01U, 0x02U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U},
            {0x01U, 0x02U, 0x00U, 0x00U, 0x01U, 0x00U, 0x02U, 0x00U},
            {0x01U, 0x02U, 0x00U, 0x00U, 0x01U, 0x0BU, 0xB8U, 0x00U},
            {0x01U, 0x02U, 0x00U, 0x00U, 0x01U, 0x0BU, 0xBAU, 0x00U}
        };
        shot_wire_frame_t wire;
        for (uint32_t part = 0U; part < 5U; ++part) {
            assert(ShotWire_Encode(&v, part, &wire));
            assert(wire.id == SHOT_FRAME_BASE + part);
            assert(memcmp(wire.data, expected[part], 8U) == 0);
        }
        assert(ShotSpeed_Encode(0x0102U, 0x01020304U, 0x1234U, &wire));
        static const uint8_t expected_speed[8] = {0x01U, 0x02U, 0x01U, 0x02U, 0x03U, 0x04U, 0x12U, 0x34U};
        assert(wire.id == SHOT_SPEED_FRAME_ID && memcmp(wire.data, expected_speed, 8U) == 0);
    }
    /* 序号策略：CONFIRMED占号发帧；SUSPECT/MERGED占号无帧留下缺口；REJECTED不占号。 */
    {
        uint32_t counter = 0U;
        uint16_t last = 0U;
        uint32_t gaps = 0U;
        const uint32_t classes[6] = {GATE_CLASS_REJECTED, GATE_CLASS_CONFIRMED,
            GATE_CLASS_SUSPECT, GATE_CLASS_MERGED, GATE_CLASS_CONFIRMED, GATE_CLASS_REJECTED};
        uint16_t emitted[2] = {0U, 0U};
        uint32_t emitted_count = 0U;
        for (uint32_t i = 0U; i < 6U; ++i) {
            if (GateEventPolicy_OccupiesSequence(classes[i])) {
                ++counter;
                if (GateEventPolicy_EmitsFrame(classes[i])) {
                    uint16_t seq = (uint16_t)counter;
                    gaps += GateEventPolicy_GapAdvance(seq, last);
                    last = seq;
                    emitted[emitted_count++] = seq;
                }
            }
        }
        assert(counter == 4U && emitted_count == 2U && emitted[0] == 1U && emitted[1] == 4U);
        assert(gaps == 2U); /* SUSPECT/MERGED占2、3留下缺口；REJECTED不占号。 */
        assert(GateEventPolicy_GapAdvance(0xFFFEU, 0xFFFFU) == 0U);
        assert(GateEventPolicy_GapAdvance(0xFFFDU, 0xFFFFU) == 0U);
        assert(GateEventPolicy_GapAdvance(1U, 0xFFFFU) == 1U); /* u16自然回绕 */
    }
    assert(ShotReport_BeginEpoch(1U) == BOARD_OK);
    ShotReport_SetContext(1U, 1U);
    shot_event_t e1 = Event(1U, 1U), e2 = Event(1U, 2U), e3 = Event(1U, 3U);
    assert(ShotReport_Publish(&e1) == BOARD_OK);
    assert(ShotReport_PublishSpeed(1U, 1U, 14250U) == BOARD_OK);
    assert(ShotReport_PublishSpeed(1U, 1U, 999U) == BOARD_INVALID); /* 超域速度必须用0xFFFF */
    assert(ShotReport_PublishSpeed(2U, 1U, 14250U) == BOARD_CONFLICT);
    assert(ShotReport_Publish(&e2) == BOARD_OK);
    assert(ShotReport_PublishSpeed(2U, 1U, SHOT_SPEED_INVALID) == BOARD_OK);
    assert(ShotReport_Publish(&e3) == BOARD_OK);
    assert(ShotReport_PublishSpeed(3U, 2U, 14250U) == BOARD_INVALID);

    frame_count = 0U;
    Drain();
    assert(frame_count == 17U);
    assert(s_shot_report.reported == 3U && s_shot_report.speed_reported == 2U);
    assert(s_shot_report.speed_queued == 2U && s_shot_report.speed_dropped == 0U);
    const uint16_t expected[17] = {
        SHOT_FRAME_BASE, SHOT_FRAME_BASE + 1U, SHOT_FRAME_BASE + 2U,
        SHOT_FRAME_BASE + 3U, SHOT_FRAME_BASE + 4U, SHOT_SPEED_FRAME_ID,
        SHOT_FRAME_BASE, SHOT_FRAME_BASE + 1U, SHOT_FRAME_BASE + 2U,
        SHOT_FRAME_BASE + 3U, SHOT_FRAME_BASE + 4U, SHOT_SPEED_FRAME_ID,
        SHOT_FRAME_BASE, SHOT_FRAME_BASE + 1U, SHOT_FRAME_BASE + 2U,
        SHOT_FRAME_BASE + 3U, SHOT_FRAME_BASE + 4U
    };
    for (uint32_t i = 0U; i < 17U; ++i) {
        assert(frames[i].id == expected[i] && frames[i].dlc == 8U);
    }
    /* 速度帧大端布局：seq u16、epoch u32、speed u16；仅对应正式确认事件。 */
    const can_raw_frame_t *sp = &frames[5];
    uint16_t seq = 0U, speed = 0U;
    uint32_t epoch = 0U;
    assert(ShotSpeed_Decode(sp->id, sp->dlc, sp->data, &seq, &epoch, &speed));
    assert(seq == 1U && epoch == 1U && speed == 14250U);
    assert(sp->data[0] == 0x00U && sp->data[1] == 0x01U && sp->data[2] == 0U &&
           sp->data[5] == 1U && sp->data[6] == 0x37U && sp->data[7] == 0xAAU);
    const can_raw_frame_t *sp2 = &frames[11];
    assert(ShotSpeed_Decode(sp2->id, sp2->dlc, sp2->data, &seq, &epoch, &speed));
    assert(seq == 2U && epoch == 1U && speed == SHOT_SPEED_INVALID);
    assert(sp2->data[6] == 0xFFU && sp2->data[7] == 0xFFU);
    /* 共享编解码边界 */
    shot_wire_frame_t wire;
    assert(ShotSpeed_Encode(1U, 0U, 14250U, &wire) == false);
    assert(ShotSpeed_Encode(1U, 1U, 40001U, &wire) == false);
    assert(ShotSpeed_Encode(1U, 1U, 999U, &wire) == false);
    assert(ShotSpeed_Encode(1U, 1U, 40000U, &wire));
    assert(!ShotSpeed_Decode(0x529U, 8U, wire.data, &seq, &epoch, &speed));
    assert(!ShotSpeed_Decode(SHOT_SPEED_FRAME_ID, 7U, wire.data, &seq, &epoch, &speed));
    uint8_t bad_speed[8];
    memcpy(bad_speed, wire.data, 8U);
    bad_speed[6] = 0x03U; bad_speed[7] = 0xE7U; /* 999 非法 */
    assert(!ShotSpeed_Decode(SHOT_SPEED_FRAME_ID, 8U, bad_speed, &seq, &epoch, &speed));

    /* 事件发布失败不占速度帧；无速度帧事件仍完整发送五帧。 */
    assert(ShotReport_Publish(&e1) == BOARD_OK);
    ShotReport_AbortPending();
    assert(s_shot_report.epoch == 0U && ShotReport_IsIdle());
    assert(ShotReport_Publish(&e1) == BOARD_INVALID);
    assert(ShotReport_BeginEpoch(1U) == BOARD_INVALID); /* 退休epoch不可复用 */
    assert(ShotReport_BeginEpoch(2U) == BOARD_OK);
    assert(ShotReport_BeginEpoch(3U) == BOARD_OK);      /* 切换新epoch退休2 */
    assert(ShotReport_BeginEpoch(2U) == BOARD_INVALID);
    assert(ShotReport_BeginEpoch(1U) == BOARD_INVALID);
    assert(ShotReport_BeginEpoch(4U) == BOARD_OK);
    assert(ShotReport_BeginEpoch(3U) == BOARD_INVALID);
    shot_event_t e4 = Event(4U, 7U);
    assert(ShotReport_Publish(&e4) == BOARD_OK);
    frame_count = 0U;
    uint32_t reported_before = s_shot_report.reported;
    Drain();
    assert(frame_count == 5U && s_shot_report.reported == reported_before + 1U);
    printf("PASS: shot speed frame 0x528 ordering after 5 frames, big-endian layout/0xFFFF, abort and retired epoch guard\n");
    return 0;
}
