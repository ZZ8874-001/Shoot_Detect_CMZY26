#ifndef APP_GATE_APP_H
#define APP_GATE_APP_H

#include "board.h"
#include "gate_profile_store.h"

typedef enum {
    GATE_MODE_OFF = 0,
    GATE_MODE_SHADOW = 1,
    GATE_MODE_ACTIVE = 2
} gate_mode_t;

/* 开发版默认 SHADOW；0.8.0 ACTIVE 候选发布时才改为 GATE_MODE_ACTIVE。 */
#ifndef GATE_VERSION_DEFAULT_MODE
#define GATE_VERSION_DEFAULT_MODE GATE_MODE_SHADOW
#endif
#define GATE_OUTPUT_DELAY_TICKS 3000U /* 30 ms 工程起点 */
#define GATE_EVENT_HISTORY_DEPTH 16U
#define GATE_OUTPUT_MAX_ATTEMPTS 8U /* 每圈一次；只重试尚未产生预约的 BUSY */

typedef enum {
    GATE_FAULT_NONE = 0,
    GATE_FAULT_QUALIFICATION,
    GATE_FAULT_STREAM,
    GATE_FAULT_OVERFLOW
} gate_fault_t;

typedef struct {
    uint32_t mode;
    uint32_t epoch;
    uint32_t detector_ready;
    uint32_t speed_ready;
    uint32_t output_ready;
    uint32_t measurement_ready;
    uint32_t candidate_count;
    uint32_t confirmed_count;
    uint32_t suspect_count;
    uint32_t merged_count;
    uint32_t rejected_count;
    uint32_t sequence_counter;
    uint32_t sequence_gaps;
    uint32_t publish_queued, publish_dropped, publish_failed;
    uint32_t pulses_scheduled, pulses_failed, pulses_expired;
    uint32_t speed_frames_queued, speed_frames_dropped;
    uint32_t speed_invalid_events;
    uint32_t guard_ignored, long_disturbance, peak_overflow, task_overflow;
    uint32_t history_busy, history_expired, stream_losses, warmups, filtered_points;
    uint32_t last_sequence, last_class, last_reason, last_flags;
    uint32_t last_speed_mm_s, last_speed_valid, last_speed_reason;
    uint64_t last_center_q8, last_out_q8;
    uint32_t fault_leaves, leave_count, profile_applies, profile_apply_error;
    uint32_t last_fault, pulse_busy_retries, pending_outputs, outputs_aborted;
} gate_metrics_t;
extern volatile gate_metrics_t s_gate;

typedef struct {
    uint32_t active_valid, source, provisional, speed_authorized, speed_ready_cal;
    uint32_t profile_id, algorithm_id, template_id, optical_assembly_id;
    uint32_t flags, crc32, profile_generation;
    uint32_t width_min_q16, width_max_q16, length_um_q16, delta_q16_samples;
    uint32_t speed_min_mm_s, speed_max_mm_s;
    uint32_t stored_profile_valid, stored_optical_valid, stored_sequence;
    uint32_t staging_revision, staging_valid;
} gate_cal_metrics_t;
extern volatile gate_cal_metrics_t s_gatecal;

typedef struct {
    uint32_t sequence, epoch, classification, reason, flags, speed_mm_s, speed_valid;
    uint64_t center_q16, out_q16;
    int32_t w_q16;
} gate_event_record_t;
extern gate_event_record_t s_gate_event_history[GATE_EVENT_HISTORY_DEPTH];
extern volatile uint32_t s_gate_event_count;
extern volatile uint32_t s_gate_event_write;

void GateApp_Init(void);
void GateApp_OnSamples(uint64_t first, uint32_t segment, uint32_t count,
                       uint64_t first_trigger_tick, const uint16_t *samples);
void GateApp_Service(bool qualified);
void GateApp_LeaveMeasurement(bool cancel_pulses);
void GateApp_DisableAutoStart(void);
board_result_t GateApp_RequestMode(uint32_t mode, bool qualified);
board_result_t GateApp_SetEpoch(uint32_t epoch);
board_result_t GateApp_ApplyStaging(uint32_t revision);
void GateApp_OnProfileChanged(void);
void GateApp_UpdateCalMetrics(void);
board_result_t GateApp_ReadField(uint32_t field, uint32_t *value);
bool GateApp_IsOccupying(void);
uint32_t GateApp_EffectiveProfileGeneration(void);
void GateApp_OnSegmentOrMaintenance(bool cancel_pulses);

#endif
