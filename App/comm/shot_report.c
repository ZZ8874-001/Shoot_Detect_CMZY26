#include "shot_report.h"
#include <string.h>
#include "sample_clock.h"
#include "pulse_out.h"
#include "main_app.h"
#include "emitter_pwm.h"

#define SHOT_REPORT_DEPTH 8U
#define SHOT_PROBE_LEAD_TICKS 1000U      /* 10 ms lead on the 10 us hardware tick grid. */
#define SHOT_REPORT_TX_TIMEOUT_MS 100U   /* 单个事件五帧在底层发送的最长时间 */
_Static_assert(SHOT_MAX_OUTPUT_LEAD_TICKS == BOARD_PULSE_MAX_FUTURE,
               "shot output lead bound must match the pulse horizon");
_Static_assert(SHOT_PROBE_LEAD_TICKS <= SHOT_MAX_OUTPUT_LEAD_TICKS,
               "probe lead must fit the output horizon");
static struct {
    shot_event_t events[SHOT_REPORT_DEPTH];
    uint16_t speed_value[SHOT_REPORT_DEPTH];
    uint8_t has_speed[SHOT_REPORT_DEPTH];
    uint32_t read, write, part, started_ms;
    bool draining;
    bool speed_draining;
    bool context_valid, have_probe;
    uint32_t segment, configuration, retired_epoch, probe_epoch;
    uint32_t retired_ring[8], retired_next;
    uint16_t probe_sequence;
} report;
volatile shot_report_metrics_t s_shot_report;

static bool Report_Retired(uint32_t epoch)
{
    if (epoch == 0U) return false;
    for (uint32_t i = 0U; i < 8U; ++i)
        if (report.retired_ring[i] == epoch) return true;
    return false;
}
static void Report_Retire(uint32_t epoch)
{
    if (epoch == 0U) return;
    report.retired_epoch = epoch;
    if (Report_Retired(epoch)) return;
    report.retired_ring[report.retired_next++ & 7U] = epoch;
}

void ShotReport_SetContext(uint32_t segment, uint32_t configuration)
{
    if (report.context_valid && (segment != report.segment || configuration != report.configuration)) {
        if (s_shot_report.epoch != 0U) Report_Retire(s_shot_report.epoch);
        s_shot_report.epoch = 0U;
        s_shot_report.aborted += report.write - report.read;
        report.read = report.write;
        report.part = 0U;
        report.draining = false;
    }
    report.segment = segment;
    report.configuration = configuration;
    report.context_valid = true;
}

board_result_t ShotReport_BeginEpoch(uint32_t epoch)
{
    /* Caller must first drain/abort old CAN TX; changing a generation mid-record
       would allow old fragments to cross a session boundary. */
    if (epoch == 0U || Report_Retired(epoch)) return BOARD_INVALID;
    if (epoch == s_shot_report.epoch) return BOARD_OK;
    if (!CanRaw_TxIdle()) return BOARD_BUSY;
    if (s_shot_report.epoch != 0U) Report_Retire(s_shot_report.epoch);
    s_shot_report.aborted += report.write - report.read;
    report.read = report.write = report.part = 0U;
    report.draining = false;
    s_shot_report.epoch = epoch;
    return BOARD_OK;
}
bool ShotReport_OnCan(const can_raw_frame_t *frame)
{
    uint32_t epoch;
    uint64_t ticks;
    shot_event_t event = {0};
    uint32_t i;
    uint16_t sequence;
    if (frame->id != SHOT_PROBE_ID) return false;
    if (frame->dlc != SHOT_WIRE_DLC ||
        frame->data[SHOT_PROBE_VERSION_OFFSET] != SHOT_WIRE_VERSION ||
        frame->data[SHOT_PROBE_OPCODE_OFFSET] != SHOT_PROBE_OPCODE) return true;
    epoch = ((uint32_t)frame->data[SHOT_PROBE_EPOCH_OFFSET] << 24U) |
            ((uint32_t)frame->data[SHOT_PROBE_EPOCH_OFFSET + 1U] << 16U) |
            ((uint32_t)frame->data[SHOT_PROBE_EPOCH_OFFSET + 2U] << 8U) |
            frame->data[SHOT_PROBE_EPOCH_OFFSET + 3U];
    sequence = ((uint16_t)frame->data[SHOT_PROBE_SEQUENCE_OFFSET] << 8U) |
               frame->data[SHOT_PROBE_SEQUENCE_OFFSET + 1U];
    if (report.have_probe && epoch == report.probe_epoch && sequence == report.probe_sequence) return true;
    /* Probes are an explicit electrical maintenance operation. Never inject
       calibration edges into an enabled optical measurement stream. */
    if ((s_app.startup_stage!=APP_START_READY&&s_app.startup_stage!=APP_START_RAW) ||
        s_app.calibration_active != 0U || s_app.measurement_ready != 0U || s_emitter.enabled != 0U || s_app.hardware_ready == 0U ||
        report.read != report.write || !CanRaw_TxIdle() ||
        !PulseOut_IsIdle()) return true;
    if (SampleClock_Capture(&ticks, NULL, NULL) != BOARD_OK) return true;
    if (s_shot_report.epoch != epoch && ShotReport_BeginEpoch(epoch) != BOARD_OK) return true;
    ticks += SHOT_PROBE_LEAD_TICKS; /* 10 ms lead, explicitly labelled in CAN metadata. */
    if (PulseOut_Schedule(PULSE_CENTER, ticks) != BOARD_OK) return true;
    if (PulseOut_Schedule(PULSE_EXIT, ticks) != BOARD_OK) {
        PulseOut_CancelAll();
        ++s_shot_report.aborted;
        return true;
    }
    event.epoch = epoch;
    event.sequence = sequence;
    event.flags = SHOT_CENTER_VALID | SHOT_EXIT_VALID | SHOT_CENTER_OUTPUT | SHOT_EXIT_OUTPUT | SHOT_CALIBRATION;
    for (i = 0U; i < SHOT_TIME_FIELDS; ++i) event.time_q8[i] = ticks << SHOT_Q8_SHIFT;
    (void)ShotReport_Publish(&event);
    report.have_probe = true;
    report.probe_epoch = epoch;
    report.probe_sequence = sequence;
    return true;
}
board_result_t ShotReport_Publish(const shot_event_t *event)
{
    if(s_app.calibration_active!=0U)return BOARD_NOT_READY;
    shot_wire_frame_t check;
    if (event == NULL || event->epoch == 0U || event->epoch != s_shot_report.epoch ||
        !ShotWire_Encode(event, 0U, &check)) return BOARD_INVALID;
    if (report.write - report.read >= SHOT_REPORT_DEPTH) {
        ++s_shot_report.dropped;
        return BOARD_FULL;
    }
    uint32_t slot = report.write % SHOT_REPORT_DEPTH;
    report.events[slot] = *event;
    report.has_speed[slot] = 0U;
    report.speed_value[slot] = SHOT_SPEED_INVALID;
    ++report.write;
    ++s_shot_report.queued;
    return BOARD_OK;
}
board_result_t ShotReport_PublishSpeed(uint16_t sequence, uint32_t epoch, uint16_t speed_mm_s)
{
    if (report.read == report.write || epoch == 0U || epoch != s_shot_report.epoch)
        return BOARD_INVALID;
    uint32_t slot = (report.write - 1U) % SHOT_REPORT_DEPTH;
    if (report.events[slot].sequence != sequence || report.events[slot].epoch != epoch)
        return BOARD_CONFLICT;
    shot_wire_frame_t wire;
    if (!ShotSpeed_Encode(sequence, epoch, speed_mm_s, &wire)) return BOARD_INVALID;
    report.speed_value[slot] = speed_mm_s;
    report.has_speed[slot] = 1U;
    ++s_shot_report.speed_queued;
    return BOARD_OK;
}
void ShotReport_AbortPending(void)
{
    uint32_t pending = report.write - report.read;
    s_shot_report.aborted += pending;
    /* 未轮到发送的速度帧随事件一起作废，不另外计为已发丢失。 */
    report.read = report.write;
    report.part = 0U;
    report.draining = false;
    report.speed_draining = false;
    memset(report.has_speed, 0, sizeof(report.has_speed));
    if (s_shot_report.epoch != 0U) {
        Report_Retire(s_shot_report.epoch);
        s_shot_report.epoch = 0U;
    }
}
void ShotReport_Service(void)
{
    shot_wire_frame_t wire;
    can_raw_frame_t frame = {0};
    uint32_t i;
    if (!CanRaw_IsReady() || report.read == report.write) return;
    if (report.draining) {
        if (!CanRaw_TxIdle()) return;
        report.draining = false;
        uint32_t slot = report.read % SHOT_REPORT_DEPTH;
        if (report.speed_draining) {
            report.speed_draining = false;
            ++s_shot_report.speed_reported;
        } else if (report.has_speed[slot] != 0U) {
            shot_wire_frame_t speed_wire;
            can_raw_frame_t speed_frame = {0};
            if (ShotSpeed_Encode(report.events[slot].sequence, report.events[slot].epoch,
                                 report.speed_value[slot], &speed_wire)) {
                speed_frame.id = speed_wire.id;
                speed_frame.dlc = SHOT_WIRE_DLC;
                for (i = 0U; i < SHOT_WIRE_DLC; ++i) speed_frame.data[i] = speed_wire.data[i];
                if (CanRaw_Send(&speed_frame) == BOARD_OK) {
                    report.speed_draining = true;
                    report.draining = true;
                    return; /* 速度帧先排空再推进到下一事件头 */
                }
            }
            ++s_shot_report.speed_dropped;
            report.has_speed[slot] = 0U;
        }
        report.part = 0U;
        ++report.read;
        /* Reported means submitted and drained, not application-level receipt. */
        ++s_shot_report.reported;
        return;
    }
    /* One fragment in the driver at a time: header cannot overtake the previous
       event's low-priority tail even with bxCAN identifier-priority mailboxes. */
    if (!CanRaw_TxIdle()) return;
    if (report.part == 0U) report.started_ms = HAL_GetTick();
    if (HAL_GetTick() - report.started_ms > SHOT_REPORT_TX_TIMEOUT_MS) {
        ++report.read;
        report.part = 0U;
        ++s_shot_report.aborted;
        return;
    }
    if (!ShotWire_Encode(&report.events[report.read % SHOT_REPORT_DEPTH], report.part, &wire)) {
        ++report.read;
        report.part = 0U;
        ++s_shot_report.aborted;
        return;
    }
    frame.id = wire.id;
    frame.dlc = SHOT_WIRE_DLC;
    for (i = 0U; i < SHOT_WIRE_DLC; ++i) frame.data[i] = wire.data[i];
    if (CanRaw_Send(&frame) == BOARD_OK && ++report.part == SHOT_FRAME_COUNT) report.draining = true;
}

bool ShotReport_IsIdle(void)
{
    return report.read == report.write && !report.draining;
}
