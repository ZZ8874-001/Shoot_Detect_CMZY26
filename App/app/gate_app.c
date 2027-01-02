#include "gate_app.h"
#include <string.h>
#include "adc_stream.h"
#include "gate_detector.h"
#include "gate_profile_store.h"
#include "gate_event_policy.h"
#include "gate_marker.h"
#include "pulse_out.h"
#include "shot_report.h"
#include "can_raw.h"
#include "sample_clock.h"

#define GATE_OUTPUT_PENDING_DEPTH GATE_TASK_DEPTH
typedef struct {
    shot_event_t event;
    uint16_t speed;
    uint8_t speed_valid;
    uint8_t attempts;
} gate_pending_output_t;

typedef struct {
    bool initialized;
    bool auto_start;
    bool stream_enabled;
    bool detector_running;
    bool tick0_valid;
    bool last_qualified;
    uint32_t tick0_segment;
    uint64_t stream_tick0; /* run_start_ticks + 1，用于样本索引→Q8硬件tick */
    uint64_t input_fence;
    uint32_t input_segment;
    uint32_t warmup_target;
    uint32_t reset_marker;
    uint32_t last_confirmed_seq;
    uint32_t sequence_counter;
    uint32_t warmups_ready;
    uint32_t adc_overruns, adc_dma_errors, adc_clock_errors, adc_read_dropped;
    gate_pending_output_t outputs[GATE_OUTPUT_PENDING_DEPTH];
    uint32_t output_read, output_count;
    gate_detector_diag_t prev_diag;
} gate_app_private_t;

static gate_app_private_t s_gate_private;
volatile gate_metrics_t s_gate;
volatile gate_cal_metrics_t s_gatecal;
gate_event_record_t s_gate_event_history[GATE_EVENT_HISTORY_DEPTH];
volatile uint32_t s_gate_event_count;
volatile uint32_t s_gate_event_write;

static void GateApp_SyncCal(void)
{
    const gate_profile_t *p = GateProfileStore_Active();
    s_gatecal.active_valid = (p != NULL) ? 1U : 0U;
    s_gatecal.source = (uint32_t)GateProfileStore_Source();
    s_gatecal.profile_generation = GateProfileStore_Generation();
    if (p != NULL) {
        s_gatecal.provisional = GateProfile_IsProvisional(p) ? 1U : 0U;
        s_gatecal.speed_authorized = GateProfile_SpeedAuthorized(p) ? 1U : 0U;
        s_gatecal.speed_ready_cal = (s_gatecal.speed_authorized != 0U && s_gatecal.provisional == 0U) ? 1U : 0U;
        s_gatecal.profile_id = p->profile_id;
        s_gatecal.algorithm_id = p->algorithm_id;
        s_gatecal.template_id = p->template_id;
        s_gatecal.optical_assembly_id = p->optical_assembly_id;
        s_gatecal.flags = p->flags;
        s_gatecal.crc32 = p->crc32;
        s_gatecal.width_min_q16 = p->width_min_q16;
        s_gatecal.width_max_q16 = p->width_max_q16;
        s_gatecal.length_um_q16 = p->length_um_q16;
        s_gatecal.delta_q16_samples = p->delta_q16_samples;
        s_gatecal.speed_min_mm_s = p->speed_min_mm_s;
        s_gatecal.speed_max_mm_s = p->speed_max_mm_s;
    } else {
        s_gatecal.provisional = 1U;
        s_gatecal.speed_authorized = 0U;
        s_gatecal.speed_ready_cal = 0U;
        s_gatecal.profile_id = 0U;
        s_gatecal.algorithm_id = 0U;
        s_gatecal.template_id = 0U;
        s_gatecal.optical_assembly_id = 0U;
        s_gatecal.flags = 0U;
        s_gatecal.crc32 = 0U;
        s_gatecal.width_min_q16 = s_gatecal.width_max_q16 = 0U;
        s_gatecal.length_um_q16 = s_gatecal.delta_q16_samples = 0U;
        s_gatecal.speed_min_mm_s = s_gatecal.speed_max_mm_s = 0U;
    }
    s_gatecal.staging_revision = s_gate_staging.revision;
    s_gatecal.staging_valid =
        (s_gate_staging.magic == GATE_STAGING_MAGIC &&
         GateProfileStore_ValidateStaging(s_gate_staging.revision) == GATE_STORE_OK) ? 1U : 0U;
}

void GateApp_UpdateCalMetrics(void)
{
    GateApp_SyncCal();
}

static void GateApp_SyncDiag(void)
{
    const gate_detector_diag_t *d = GateDetector_Diagnostics();
    s_gate.guard_ignored += d->guard_ignored - s_gate_private.prev_diag.guard_ignored;
    s_gate.long_disturbance += d->long_disturbance - s_gate_private.prev_diag.long_disturbance;
    s_gate.peak_overflow += d->peak_overflow - s_gate_private.prev_diag.peak_overflow;
    s_gate.task_overflow += d->task_overflow - s_gate_private.prev_diag.task_overflow;
    s_gate.history_busy += d->history_busy - s_gate_private.prev_diag.history_busy;
    s_gate.history_expired += d->history_expired - s_gate_private.prev_diag.history_expired;
    s_gate.stream_losses += d->discontinuity_resets - s_gate_private.prev_diag.discontinuity_resets;
    s_gate.candidate_count += d->tasks_created - s_gate_private.prev_diag.tasks_created;
    s_gate.filtered_points += d->filtered_points - s_gate_private.prev_diag.filtered_points;
    s_gate_private.prev_diag = *d;
}

static void GateApp_ResetDetectorSync(void)
{
    GateDetector_Reset();
    memset(&s_gate_private.prev_diag, 0, sizeof(s_gate_private.prev_diag));
}

static gate_history_status_t Gate_ReadHistory(void *context, uint64_t first, uint16_t count,
                                             uint16_t *raw_out, uint16_t *got)
{
    (void)context;
    *got = 0U;
    if (raw_out == NULL || count == 0U) return GATE_HIST_EXPIRED;
    adc_stream_snapshot_t snapshot;
    board_result_t status = AdcStream_GetSnapshot(&snapshot);
    if (status == BOARD_BUSY) return GATE_HIST_BUSY;
    if (status != BOARD_OK || !AdcStream_IsRunning()) return GATE_HIST_EXPIRED;
    if (first >= snapshot.written) return GATE_HIST_BUSY; /* 未来样本尚未产生 */
    uint64_t avail = snapshot.written - first;
    uint32_t want = (avail < count) ? (uint32_t)avail : (uint32_t)count;
    adc_stream_view_t view;
    status = AdcStream_GetView(&snapshot, first, want, &view);
    if (status == BOARD_BUSY) return GATE_HIST_BUSY;
    if (status != BOARD_OK) return GATE_HIST_EXPIRED;
    uint32_t total = view.length[0] + view.length[1];
    if (total == 0U || total > count) return GATE_HIST_EXPIRED;
    uint32_t pos = 0U;
    for (uint32_t part = 0U; part < 2U; ++part) {
        for (uint32_t i = 0U; i < view.length[part]; ++i)
            raw_out[pos++] = view.part[part][i];
    }
    adc_stream_snapshot_t after;
    status = AdcStream_GetSnapshot(&after);
    if (status == BOARD_BUSY) return GATE_HIST_BUSY;
    if (status != BOARD_OK) return GATE_HIST_EXPIRED;
    status = AdcStream_ValidateView(&view, &after);
    if (status == BOARD_BUSY) return GATE_HIST_BUSY;
    if (status != BOARD_OK) return GATE_HIST_EXPIRED;
    *got = (uint16_t)total;
    return GATE_HIST_OK;
}

static gate_history_t s_gate_history = { Gate_ReadHistory, NULL };

static void GateApp_ReinitDetector(void)
{
    const gate_profile_t *p = GateProfileStore_Active();
    GateDetector_Init(p, &s_gate_history);
    memset(&s_gate_private.prev_diag, 0, sizeof(s_gate_private.prev_diag));
    s_gate_private.warmup_target = 0U;
    s_gate_private.reset_marker = 0U;
    s_gate_private.warmups_ready = 0U;
}

static bool GateApp_StartDetector(uint32_t mode, const adc_stream_snapshot_t *boundary)
{
    const gate_profile_t *p = GateProfileStore_Active();
    if (p == NULL || GateProfile_Validate(p) != GATE_PROFILE_OK) return false;
    adc_stream_snapshot_t local;
    if (boundary == NULL) {
        if (AdcStream_GetSnapshot(&local) != BOARD_OK) return false;
        boundary = &local;
    }
    GateApp_SyncDiag();
    GateApp_ReinitDetector();
    s_gate_private.detector_running = true;
    s_gate_private.stream_enabled = true;
    s_gate_private.warmup_target = 1U;
    s_gate_private.reset_marker = 0U;
    s_gate_private.sequence_counter = 0U;
    s_gate_private.last_confirmed_seq = 0U;
    s_gate.sequence_counter = 0U;
    s_gate_private.tick0_valid = false;
    /* 跳过切换前已触发的组，包括尚在ADC/DMA途中的一组，而不只看消费游标。 */
    s_gate_private.input_fence = boundary->trigger_ticks - boundary->run_start_ticks;
    s_gate_private.input_segment = boundary->segment;
    s_gate_private.adc_overruns = s_adc.overruns;
    s_gate_private.adc_dma_errors = s_adc.dma_errors;
    s_gate_private.adc_clock_errors = s_adc.clock_errors;
    s_gate_private.adc_read_dropped = s_adc.read_dropped;
    s_gate.mode = mode;
    s_gate.detector_ready = 0U;
    s_gate.output_ready = 0U;
    s_gate.speed_ready = 0U;
    s_gate.measurement_ready = 0U;
    return true;
}

void GateApp_Init(void)
{
    memset(&s_gate_private, 0, sizeof(s_gate_private));
    memset((void *)&s_gate, 0, sizeof(s_gate));
    memset((void *)&s_gatecal, 0, sizeof(s_gatecal));
    memset(s_gate_event_history, 0, sizeof(s_gate_event_history));
    s_gate_event_count = 0U;
    s_gate_event_write = 0U;
    s_gate_private.auto_start = true;
    s_gate_private.initialized = true;
    GateApp_ReinitDetector();
    GateApp_SyncCal();
}

void GateApp_DisableAutoStart(void)
{
    s_gate_private.auto_start = false;
}

void GateApp_LeaveMeasurement(bool cancel_pulses)
{
    GateApp_SyncDiag();
    GateMarker_OnGateLeave();
    s_gate_private.stream_enabled = false;
    s_gate_private.detector_running = false;
    s_gate_private.auto_start = false;
    s_gate_private.warmup_target = 0U;
    s_gate_private.tick0_valid = false;
    GateApp_ResetDetectorSync();
    s_gate.mode = GATE_MODE_OFF;
    s_gate.detector_ready = 0U;
    s_gate.output_ready = 0U;
    s_gate.speed_ready = 0U;
    s_gate.measurement_ready = 0U;
    s_gate.sequence_counter = 0U;
    s_gate_private.sequence_counter = 0U;
    s_gate_private.last_confirmed_seq = 0U;
    s_gate.epoch = 0U;
    s_gate.outputs_aborted += s_gate_private.output_count;
    s_gate_private.output_count = s_gate_private.output_read = 0U;
    s_gate.pending_outputs = 0U;
    ShotReport_AbortPending();
    if (cancel_pulses) PulseOut_CancelAll();
    ++s_gate.leave_count;
}

void GateApp_OnSegmentOrMaintenance(bool cancel_pulses)
{
    GateApp_LeaveMeasurement(cancel_pulses);
}

static void GateApp_Fail(gate_fault_t reason)
{
    ++s_gate.fault_leaves;
    s_gate.last_fault = (uint32_t)reason;
    GateApp_LeaveMeasurement(true);
}

static bool GateApp_CheckStreamFault(void)
{
    const gate_detector_diag_t *d = GateDetector_Diagnostics();
    if (s_adc.overruns != s_gate_private.adc_overruns ||
        s_adc.dma_errors != s_gate_private.adc_dma_errors ||
        s_adc.clock_errors != s_gate_private.adc_clock_errors ||
        s_adc.read_dropped != s_gate_private.adc_read_dropped ||
        d->discontinuity_resets != s_gate_private.reset_marker) {
        GateApp_Fail(GATE_FAULT_STREAM);
        return true;
    }
    /* 无法知道溢出中丢了几发，不能继续用连续序号掩盖首发不确定性。 */
    if (d->task_overflow != 0U || d->peak_overflow != 0U) {
        GateApp_Fail(GATE_FAULT_OVERFLOW);
        return true;
    }
    return false;
}

void GateApp_OnSamples(uint64_t first, uint32_t segment, uint32_t count,
                       uint64_t first_trigger_tick, const uint16_t *samples)
{
    if (!s_gate_private.initialized || !s_gate_private.detector_running ||
        !s_gate_private.stream_enabled || samples == NULL || count == 0U)
        return;
    if (GateApp_CheckStreamFault()) return;
    if (segment != s_gate_private.input_segment) {
        ++s_gate.stream_losses;
        GateApp_Fail(GATE_FAULT_STREAM);
        return;
    }
    if (first < s_gate_private.input_fence) {
        uint64_t skip = s_gate_private.input_fence - first;
        if (skip >= count) return;
        first += skip;
        first_trigger_tick += skip;
        samples += (uint32_t)skip;
        count -= (uint32_t)skip;
    }
    if (first_trigger_tick >= first) {
        s_gate_private.stream_tick0 = first_trigger_tick - first;
        s_gate_private.tick0_segment = segment;
        s_gate_private.tick0_valid = true;
    }
    (void)GateDetector_OnSamples(segment, first, samples, count);
    GateApp_SyncDiag();
    /* 在主循环继续服务脉冲之前撤销输出，不能等下一轮才处置数据缺口。 */
    (void)GateApp_CheckStreamFault();
}

static void GateApp_RecordHistory(const gate_result_t *r, uint32_t seq, uint32_t speed,
                                  uint32_t speed_valid)
{
    uint32_t slot = s_gate_event_write % GATE_EVENT_HISTORY_DEPTH;
    gate_event_record_t *h = &s_gate_event_history[slot];
    h->sequence = seq;
    h->epoch = s_gate.epoch;
    h->classification = r->classification;
    h->reason = r->reason;
    h->flags = r->flags;
    h->speed_mm_s = speed;
    h->speed_valid = speed_valid;
    h->center_q16 = r->center_q16;
    h->out_q16 = r->out_q16;
    h->w_q16 = r->w_q16;
    s_gate_event_write = (slot + 1U) % GATE_EVENT_HISTORY_DEPTH;
    ++s_gate_event_count;
}

static uint32_t GateApp_GapAdvance(uint32_t submitted, uint32_t previous_emitted)
{
    return GateEventPolicy_GapAdvance((uint16_t)submitted, (uint16_t)previous_emitted);
}

static void GateApp_PublishOutput(const gate_pending_output_t *pending)
{
    const shot_event_t *event = &pending->event;
    /* 头帧 epoch 必须同时等于本地会话和上报层当前会话，任何不一致都不能发帧。 */
    if (event->epoch == 0U || event->epoch != s_gate.epoch ||
        event->epoch != s_shot_report.epoch) {
        ++s_gate.publish_failed;
        ++s_gate.speed_frames_dropped;
        return;
    }
    board_result_t published = ShotReport_Publish(event);
    if (published == BOARD_OK) {
        ++s_gate.publish_queued;
        s_gate.sequence_gaps += GateApp_GapAdvance(event->sequence, s_gate_private.last_confirmed_seq);
        s_gate_private.last_confirmed_seq = event->sequence;
        if (pending->speed_valid == 0U) ++s_gate.speed_invalid_events;
        if (ShotReport_PublishSpeed(event->sequence, event->epoch, pending->speed) == BOARD_OK)
            ++s_gate.speed_frames_queued;
        else ++s_gate.speed_frames_dropped;
    } else {
        ++s_gate.publish_failed;
        if (published == BOARD_FULL) ++s_gate.publish_dropped;
        ++s_gate.speed_frames_dropped;
    }
}

static void GateApp_ServiceOutput(void)
{
    if (s_gate_private.output_count == 0U) return;
    gate_pending_output_t *pending = &s_gate_private.outputs[s_gate_private.output_read];
    uint64_t center = pending->event.time_q8[2] >> 8U;
    uint64_t exit = pending->event.time_q8[3] >> 8U;
    uint64_t latest = (center > exit) ? center : exit;
    uint64_t cached = SampleClock_CachedTicks();
    uint32_t mask = 0U;
    board_result_t result;
    ++pending->attempts;
    if (latest < cached || latest - cached < BOARD_PULSE_LEAD_TICKS) {
        result = BOARD_EXPIRED;
    } else {
        result = PulseOut_SchedulePair(exit, center, &mask);
    }
    /* BUSY 契约为尚未预约任何一路；已部分成功的事件绝不整对重试。 */
    if (result == BOARD_BUSY && mask == 0U && pending->attempts < GATE_OUTPUT_MAX_ATTEMPTS) {
        ++s_gate.pulse_busy_retries;
        return;
    }
    if ((mask & (1UL << PULSE_EXIT)) != 0U) {
        ++s_gate.pulses_scheduled;
        pending->event.flags |= SHOT_EXIT_OUTPUT;
    }
    if ((mask & (1UL << PULSE_CENTER)) != 0U) {
        ++s_gate.pulses_scheduled;
        pending->event.flags |= SHOT_CENTER_OUTPUT;
    }
    if (result == BOARD_EXPIRED) ++s_gate.pulses_expired;
    if (mask != ((1UL << BOARD_PULSE_CHANNELS) - 1UL)) ++s_gate.pulses_failed;
    GateApp_PublishOutput(pending);
    s_gate_private.output_read = (s_gate_private.output_read + 1U) % GATE_OUTPUT_PENDING_DEPTH;
    --s_gate_private.output_count;
    s_gate.pending_outputs = s_gate_private.output_count;
}

static void GateApp_ProcessResult(const gate_result_t *r)
{
    s_gate.last_class = r->classification;
    s_gate.last_reason = r->reason;
    s_gate.last_flags = r->flags;
    if (r->classification == GATE_CLASS_REJECTED) {
        ++s_gate.rejected_count;
        GateApp_RecordHistory(r, 0U, 0U, 0U);
        return;
    }
    if (r->classification == GATE_CLASS_CONFIRMED) ++s_gate.confirmed_count;
    else if (r->classification == GATE_CLASS_SUSPECT) ++s_gate.suspect_count;
    else if (r->classification == GATE_CLASS_MERGED) ++s_gate.merged_count;

    if (s_gate.mode == GATE_MODE_SHADOW) {
        s_gate.last_speed_mm_s = r->speed_mm_s;
        s_gate.last_speed_valid = r->speed_valid;
        s_gate.last_speed_reason = r->speed_reason;
        GateApp_RecordHistory(r, 0U, r->speed_mm_s, r->speed_valid);
        return;
    }
    if (s_gate.mode != GATE_MODE_ACTIVE) return;

    if (s_gate.epoch == 0U || s_shot_report.epoch != s_gate.epoch) {
        GateApp_Fail(GATE_FAULT_QUALIFICATION);
        return;
    }
    uint16_t seq = 0U;
    if (GateEventPolicy_OccupiesSequence(r->classification)) {
        ++s_gate_private.sequence_counter;
        s_gate.sequence_counter = s_gate_private.sequence_counter;
        seq = (uint16_t)s_gate_private.sequence_counter;
    }
    uint16_t speed_value = SHOT_SPEED_INVALID;
    uint32_t speed_valid = 0U;
    if (r->speed_valid != 0U && (r->flags & GATE_RESULT_FLAG_SPEED_FORMAL) != 0U) {
        speed_value = (uint16_t)r->speed_mm_s;
        speed_valid = 1U;
    }
    s_gate.last_sequence = seq;
    s_gate.last_speed_mm_s = (speed_valid != 0U) ? speed_value : 0U;
    s_gate.last_speed_valid = speed_valid;
    s_gate.last_speed_reason = r->speed_reason;

    if (!GateEventPolicy_EmitsFrame(r->classification)) {
        /* SUSPECT/MERGED 在已建立 epoch 内占用序号但不发正式帧，下一条 CONFIRMED 保留缺口。 */
        GateApp_RecordHistory(r, seq, (uint32_t)speed_value, speed_valid);
        return;
    }

    GateApp_RecordHistory(r, seq, (uint32_t)speed_value, speed_valid);
    bool timing = s_gate_private.tick0_valid &&
                  s_gate_private.tick0_segment == r->segment;
    if (!timing) {
        ++s_gate.pulses_failed;
        GateApp_Fail(GATE_FAULT_STREAM);
        return;
    }
    if (s_gate_private.output_count >= GATE_OUTPUT_PENDING_DEPTH) {
        GateApp_Fail(GATE_FAULT_OVERFLOW);
        return;
    }
    uint32_t slot = (s_gate_private.output_read + s_gate_private.output_count) % GATE_OUTPUT_PENDING_DEPTH;
    gate_pending_output_t *pending = &s_gate_private.outputs[slot];
    memset(pending, 0, sizeof(*pending));
    pending->speed = speed_value;
    pending->speed_valid = (uint8_t)speed_valid;
    shot_event_t *event = &pending->event;
    event->epoch = s_gate.epoch;
    event->sequence = seq;
    event->flags = SHOT_CENTER_VALID | SHOT_EXIT_VALID;
    event->time_q8[0] = (s_gate_private.stream_tick0 << 8U) + ((r->center_q16 + 128ULL) >> 8U);
    event->time_q8[1] = (s_gate_private.stream_tick0 << 8U) + ((r->out_q16 + 128ULL) >> 8U);
    event->time_q8[2] = ((event->time_q8[0] + 255ULL) / 256ULL + GATE_OUTPUT_DELAY_TICKS) << 8U;
    event->time_q8[3] = ((event->time_q8[1] + 255ULL) / 256ULL + GATE_OUTPUT_DELAY_TICKS) << 8U;
    s_gate.last_center_q8 = event->time_q8[0];
    s_gate.last_out_q8 = event->time_q8[1];
    ++s_gate_private.output_count;
    s_gate.pending_outputs = s_gate_private.output_count;
}

void GateApp_Service(bool qualified)
{
    if (!s_gate_private.initialized) return;
    s_gate_private.last_qualified = qualified;
    if (s_gate.mode != GATE_MODE_OFF) {
        if (!qualified || !s_gate_private.detector_running) {
            GateApp_Fail(GATE_FAULT_QUALIFICATION);
            return;
        }
        /* ACTIVE 只接受已确认 epoch，且上报层必须与本地会话同一代。 */
        if (s_gate.mode == GATE_MODE_ACTIVE &&
            (s_gate.epoch == 0U || s_shot_report.epoch != s_gate.epoch)) {
            GateApp_Fail(GATE_FAULT_QUALIFICATION);
            return;
        }
        if (GateApp_CheckStreamFault()) return;
        GateDetector_Service();
        gate_result_t result;
        while (GateDetector_PopResult(&result)) GateApp_ProcessResult(&result);
        if (s_gate.mode == GATE_MODE_OFF) return;
        GateApp_ServiceOutput();
        GateApp_SyncDiag();
        const gate_detector_diag_t *d = GateDetector_Diagnostics();
        if (s_gate_private.warmup_target != 0U && d->warmups >= s_gate_private.warmup_target) {
            if (s_gate.detector_ready == 0U) ++s_gate_private.warmups_ready;
            s_gate.detector_ready = 1U;
        }
        s_gate.output_ready = (s_gate.detector_ready != 0U && qualified) ? 1U : 0U;
        s_gate.speed_ready = (s_gate.detector_ready != 0U && s_gatecal.speed_ready_cal != 0U) ? 1U : 0U;
        s_gate.measurement_ready = (s_gate.mode == GATE_MODE_ACTIVE &&
                                    s_gate.detector_ready != 0U && s_gate.output_ready != 0U) ? 1U : 0U;
    } else if (s_gate_private.auto_start && qualified) {
        if (GateApp_StartDetector(GATE_VERSION_DEFAULT_MODE, NULL)) {
            s_gate_private.auto_start = false;
        }
    }
}

board_result_t GateApp_RequestMode(uint32_t mode, bool qualified)
{
    if (mode > (uint32_t)GATE_MODE_ACTIVE) return BOARD_INVALID;
    if (mode == (uint32_t)GATE_MODE_OFF) {
        GateApp_LeaveMeasurement(true);
        return BOARD_OK;
    }
    if (!s_gate_private.initialized || GateProfileStore_Active() == NULL) return BOARD_NOT_READY;
    if (GateMarker_BlocksModeChange(mode)) return BOARD_BUSY;
    /* ACTIVE 只接受已确认非零 epoch，不再允许无会话的本地 GPIO 输出。 */
    if (mode == (uint32_t)GATE_MODE_ACTIVE &&
        (s_gate.epoch == 0U || s_shot_report.epoch != s_gate.epoch))
        return BOARD_NOT_READY;
    if (mode == s_gate.mode) {
        s_gate_private.auto_start = false;
        return BOARD_OK;
    }
    if (!qualified) return BOARD_NOT_READY;
    if (s_gate.mode == GATE_MODE_OFF) {
        s_gate_private.auto_start = false;
        if (!GateApp_StartDetector(mode, NULL)) return BOARD_NOT_READY;
        GateMarker_OnModeChanged(mode);
        return BOARD_OK;
    }
    if (mode == (uint32_t)GATE_MODE_ACTIVE && s_gate.detector_ready == 0U)
        return BOARD_NOT_READY;
    /* 模式边界不能把 SHADOW 候选升级为正式事件；ACTIVE 退出还要撤销预约和会话。 */
    if (s_gate.mode == GATE_MODE_ACTIVE) GateApp_LeaveMeasurement(true);
    s_gate_private.auto_start = false;
    if (!GateApp_StartDetector(mode, NULL)) return BOARD_NOT_READY;
    GateMarker_OnModeChanged(mode);
    return BOARD_OK;
}

board_result_t GateApp_SetEpoch(uint32_t epoch)
{
    if (epoch == 0U) return BOARD_INVALID;
    if (s_gate.mode == GATE_MODE_ACTIVE || GateMarker_BlocksEpochChange()) return BOARD_BUSY;
    if (s_gate_private.output_count != 0U || !PulseOut_IsIdle() || !ShotReport_IsIdle() || !CanRaw_TxIdle()) return BOARD_BUSY;
    if (s_gate.epoch == epoch) return BOARD_OK;
    /* 快照BUSY时保持原会话，不能先退休epoch再发现边界不可用。 */
    adc_stream_snapshot_t boundary;
    if (s_gate_private.detector_running) {
        board_result_t captured = AdcStream_GetSnapshot(&boundary);
        if (captured != BOARD_OK) return captured;
    }
    board_result_t result = ShotReport_BeginEpoch(epoch);
    if (result != BOARD_OK) return result;
    /* 新会话从其后的真实样本重新预热，禁止接纳会话建立前尚未完成的事件。 */
    if (s_gate_private.detector_running && !GateApp_StartDetector(s_gate.mode, &boundary)) {
        GateApp_LeaveMeasurement(true);
        return BOARD_NOT_READY;
    }
    s_gate.epoch = epoch;
    s_gate.sequence_counter = 0U;
    s_gate_private.sequence_counter = 0U;
    s_gate_private.last_confirmed_seq = 0U;
    return BOARD_OK;
}

board_result_t GateApp_ApplyStaging(uint32_t revision)
{
    if (s_gate.mode != GATE_MODE_OFF || s_gate_private.detector_running ||
        s_gate_private.stream_enabled || GateMarker_IsActive())
        return BOARD_BUSY;
    gate_profile_store_error_t err = GateProfileStore_ApplyStaging(revision);
    s_gate.profile_apply_error = (uint32_t)err;
    if (err != GATE_STORE_OK) return BOARD_INVALID;
    ++s_gate.profile_applies;
    GateApp_OnProfileChanged();
    return BOARD_OK;
}

void GateApp_OnProfileChanged(void)
{
    if (s_gate_private.initialized) {
        GateApp_SyncDiag();
        GateApp_ResetDetectorSync();
        s_gate_private.detector_running = false;
        s_gate_private.stream_enabled = false;
        s_gate_private.warmup_target = 0U;
        s_gate.detector_ready = 0U;
        s_gate.output_ready = 0U;
        s_gate.measurement_ready = 0U;
        GateApp_ReinitDetector();
        if (s_gate.epoch != 0U) {
            ShotReport_AbortPending();
            s_gate.epoch = 0U;
            s_gate.sequence_counter = 0U;
            s_gate_private.sequence_counter = 0U;
            s_gate_private.last_confirmed_seq = 0U;
        }
        GateApp_SyncCal();
    }
}

bool GateApp_IsOccupying(void)
{
    return s_gate_private.detector_running || s_gate_private.stream_enabled ||
           s_gate.mode != GATE_MODE_OFF;
}

uint32_t GateApp_EffectiveProfileGeneration(void)
{
    return GateProfileStore_Generation();
}

board_result_t GateApp_ReadField(uint32_t field, uint32_t *value)
{
    if (value == NULL) return BOARD_INVALID;
    switch (field) {
    case 0x000U: *value = s_gate.mode; break;
    case 0x001U: *value = s_gate.epoch; break;
    case 0x002U: *value = s_gate.detector_ready; break;
    case 0x003U: *value = s_gate.speed_ready; break;
    case 0x004U: *value = s_gate.output_ready; break;
    case 0x005U: *value = s_gate.measurement_ready; break;
    case 0x006U: *value = GateProfileStore_Generation(); break;
    case 0x010U: *value = s_gate.candidate_count; break;
    case 0x011U: *value = s_gate.confirmed_count; break;
    case 0x012U: *value = s_gate.suspect_count; break;
    case 0x013U: *value = s_gate.merged_count; break;
    case 0x014U: *value = s_gate.rejected_count; break;
    case 0x015U: *value = s_gate.sequence_counter; break;
    case 0x016U: *value = s_gate.sequence_gaps; break;
    case 0x020U: *value = s_gate.last_sequence; break;
    case 0x021U: *value = s_gate.last_class; break;
    case 0x022U: *value = s_gate.last_reason; break;
    case 0x023U: *value = s_gate.last_speed_mm_s; break;
    case 0x024U: *value = s_gate.last_speed_valid; break;
    case 0x025U: *value = s_gate.last_flags; break;
    case 0x026U: *value = s_gate.last_speed_reason; break;
    case 0x030U: *value = s_gatecal.profile_id; break;
    case 0x031U: *value = s_gatecal.algorithm_id; break;
    case 0x032U: *value = s_gatecal.template_id; break;
    case 0x033U: *value = s_gatecal.optical_assembly_id; break;
    case 0x034U: *value = s_gatecal.flags; break;
    case 0x035U: *value = s_gatecal.source; break;
    case 0x036U: *value = s_gatecal.crc32; break;
    case 0x037U: *value = s_gatecal.active_valid; break;
    case 0x038U: *value = s_gatecal.speed_ready_cal; break;
    case 0x039U: *value = s_gatecal.provisional; break;
    case 0x040U: *value = s_gate.peak_overflow; break;
    case 0x041U: *value = s_gate.task_overflow; break;
    case 0x042U: *value = s_gate.history_busy; break;
    case 0x043U: *value = s_gate.history_expired; break;
    case 0x044U: *value = s_gate.stream_losses; break;
    case 0x045U: *value = s_gate.fault_leaves; break;
    case 0x046U: *value = s_gate.last_fault; break;
    case 0x050U: *value = s_gate.pulses_scheduled; break;
    case 0x051U: *value = s_gate.pulses_failed; break;
    case 0x052U: *value = s_gate.publish_dropped; break;
    case 0x053U: *value = s_gate.speed_frames_queued; break;
    case 0x054U: *value = s_gate.speed_invalid_events; break;
    case 0x055U: *value = s_gate.publish_queued; break;
    case 0x056U: *value = s_gate.publish_failed; break;
    case 0x057U: *value = s_gate.pulse_busy_retries; break;
    case 0x058U: *value = s_gate.pending_outputs; break;
    case 0x059U: *value = s_gate.outputs_aborted; break;
    case 0x060U: *value = s_gate_event_count; break;
    case 0x061U: *value = s_gate_event_write; break;
    default: return BOARD_INVALID;
    }
    return BOARD_OK;
}
