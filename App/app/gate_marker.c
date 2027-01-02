#include "gate_marker.h"
#include <string.h>
#include "cal_control.h"
#include "can_raw.h"
#include "pulse_out.h"
#include "sample_clock.h"
#include "shot_report.h"
#include "gate_app.h"

typedef struct {
    bool valid;
    uint32_t arm_argument;
    uint32_t point_index;
    uint32_t marker_seq;
    uint32_t target_tick;
    uint64_t target_q8;
    uint32_t request_mask;
    uint32_t scheduled_mask;
    uint32_t outcome;
    uint32_t schedule_result;
} gate_marker_result_t;

typedef struct {
    gate_marker_state_t state;
    uint32_t task_id;
    uint32_t marker_seq;
    uint32_t point_count;
    uint32_t segment;
    uint32_t config_generation;
    uint32_t clock_generation;
    uint32_t adc_errors;
    uint32_t start_epoch;
    uint32_t qualification;
    uint32_t bound_epoch;
    uint32_t invalid_reason;
    uint32_t prepared_ms;
    gate_marker_result_t results[GATE_MARKER_MAX_POINTS];
} gate_marker_private_t;
static gate_marker_private_t s_marker_private;
volatile gate_marker_metrics_t s_marker;

static bool Marker_EnvironmentMatches(const gate_marker_env_t *env)
{
    return (env != NULL) && env->qualified && env->startup_ready &&
        !env->calibration_active && !env->store_pending && !env->hp_active &&
        !env->diag_active && env->light_on && env->power_qualified && env->clock_qualified &&
        env->segment == s_marker_private.segment &&
        env->config_generation == s_marker_private.config_generation &&
        env->clock_generation == s_marker_private.clock_generation &&
        env->adc_errors == s_marker_private.adc_errors;
}

static void Marker_SyncObservation(void)
{
    s_marker.state = (uint32_t)s_marker_private.state;
    s_marker.task_id = s_marker_private.task_id;
    s_marker.marker_seq = s_marker_private.marker_seq;
    s_marker.point_count = s_marker_private.point_count;
    s_marker.segment = s_marker_private.segment;
    s_marker.config_generation = s_marker_private.config_generation;
    s_marker.clock_generation = s_marker_private.clock_generation;
    s_marker.start_epoch = s_marker_private.start_epoch;
    s_marker.qualification = s_marker_private.qualification;
    s_marker.invalid_reason = s_marker_private.invalid_reason;
    s_marker.bound_epoch = s_marker_private.bound_epoch;
}

static void Marker_Invalidate(gate_marker_invalid_t reason)
{
    if (s_marker_private.state == GATE_MARKER_STATE_IDLE) return;
    if (!PulseOut_IsIdle()) PulseOut_CancelAll();
    s_marker_private.state = GATE_MARKER_STATE_INVALIDATED;
    s_marker_private.invalid_reason = (uint32_t)reason;
    s_marker_private.bound_epoch = 0U;
    ++s_marker.invalidated;
    if (reason == GATE_MARKER_INVALID_TIMEOUT) ++s_marker.timeouts;
    Marker_SyncObservation();
}

void GateMarker_Init(void)
{
    memset(&s_marker_private, 0, sizeof(s_marker_private));
    memset((void *)&s_marker, 0, sizeof(s_marker));
    Marker_SyncObservation();
}

bool GateMarker_IsActive(void)
{
    return s_marker_private.state == GATE_MARKER_STATE_PREPARED ||
           s_marker_private.state == GATE_MARKER_STATE_AWAIT_BIND;
}

bool GateMarker_BlocksEpochChange(void)
{
    /* 标记进行中(仍为OFF)不得先建会话；切SHADOW进入AWAIT_BIND后允许0x35建epoch。 */
    return s_marker_private.state == GATE_MARKER_STATE_PREPARED;
}

bool GateMarker_BlocksModeChange(uint32_t target_mode)
{
    if (s_marker_private.state == GATE_MARKER_STATE_PREPARED) {
        if (target_mode == (uint32_t)GATE_MODE_OFF) return false; /* OFF即作废 */
        if (target_mode == (uint32_t)GATE_MODE_SHADOW) return !PulseOut_IsIdle();
        return true; /* 标记未结束禁止直接进入ACTIVE */
    }
    if (s_marker_private.state == GATE_MARKER_STATE_AWAIT_BIND) {
        return target_mode == (uint32_t)GATE_MODE_ACTIVE;
    }
    return false;
}

void GateMarker_OnModeChanged(uint32_t new_mode)
{
    if (s_marker_private.state == GATE_MARKER_STATE_PREPARED) {
        if (new_mode == (uint32_t)GATE_MODE_SHADOW) {
            s_marker_private.state = GATE_MARKER_STATE_AWAIT_BIND;
        } else if (new_mode != (uint32_t)GATE_MODE_OFF) {
            Marker_Invalidate(GATE_MARKER_INVALID_CONDITION);
        }
        Marker_SyncObservation();
    } else if (s_marker_private.state == GATE_MARKER_STATE_AWAIT_BIND &&
               new_mode != (uint32_t)GATE_MODE_SHADOW) {
        Marker_Invalidate(GATE_MARKER_INVALID_CONDITION);
    }
}

void GateMarker_OnGateLeave(void)
{
    if (s_marker_private.state == GATE_MARKER_STATE_PREPARED ||
        s_marker_private.state == GATE_MARKER_STATE_AWAIT_BIND ||
        s_marker_private.state == GATE_MARKER_STATE_BOUND) {
        Marker_Invalidate(GATE_MARKER_INVALID_GATE_LEAVE);
    }
}

void GateMarker_Service(const gate_marker_env_t *env)
{
    if (s_marker_private.state == GATE_MARKER_STATE_IDLE) return;
    if (s_marker_private.state == GATE_MARKER_STATE_INVALIDATED) return;
    if (s_marker_private.state == GATE_MARKER_STATE_BOUND) {
        if (!Marker_EnvironmentMatches(env) ||
            env->gate_epoch != s_marker_private.bound_epoch ||
            env->report_epoch != s_marker_private.bound_epoch ||
            (env->mode != (uint32_t)GATE_MODE_SHADOW &&
             env->mode != (uint32_t)GATE_MODE_ACTIVE)) {
            Marker_Invalidate(GATE_MARKER_INVALID_SESSION);
        }
        return;
    }
    if (env != NULL && (HAL_GetTick() - s_marker_private.prepared_ms) >= GATE_MARKER_TASK_TIMEOUT_MS) {
        Marker_Invalidate(GATE_MARKER_INVALID_TIMEOUT);
        return;
    }
    if (!Marker_EnvironmentMatches(env)) {
        Marker_Invalidate(GATE_MARKER_INVALID_CONDITION);
        return;
    }
    if (s_marker_private.state == GATE_MARKER_STATE_PREPARED &&
        env->mode != (uint32_t)GATE_MODE_OFF) {
        Marker_Invalidate(GATE_MARKER_INVALID_CONDITION);
    } else if (s_marker_private.state == GATE_MARKER_STATE_AWAIT_BIND &&
               env->mode != (uint32_t)GATE_MODE_SHADOW) {
        Marker_Invalidate(GATE_MARKER_INVALID_SESSION);
    }
}

static board_result_t Marker_Prepare(uint32_t task_id, uint32_t *value,
                                     const gate_marker_env_t *env)
{
    uint32_t i;
    if (task_id == 0U) return BOARD_INVALID;
    if (env == NULL) return BOARD_NOT_READY;
    if (s_marker_private.state == GATE_MARKER_STATE_PREPARED ||
        s_marker_private.state == GATE_MARKER_STATE_AWAIT_BIND) {
        if (task_id == s_marker_private.task_id) {
            if (value != NULL) *value = s_marker_private.segment;
            return BOARD_OK;
        }
        return BOARD_BUSY;
    }
    if (s_marker_private.state == GATE_MARKER_STATE_BOUND && task_id == s_marker_private.task_id) {
        if (value != NULL) *value = s_marker_private.segment;
        return BOARD_OK;
    }
    if (!env->qualified || !env->startup_ready || env->calibration_active ||
        env->store_pending || env->hp_active || env->diag_active || !env->light_on ||
        !env->power_qualified || !env->clock_qualified ||
        env->mode != (uint32_t)GATE_MODE_OFF || env->gate_epoch != 0U ||
        env->report_epoch != 0U) {
        return BOARD_NOT_READY;
    }
    if (!PulseOut_IsIdle() || !ShotReport_IsIdle() || !CanRaw_TxIdle() ||
        env->gate_occupying || env->detector_has_work || env->pending_outputs != 0U) {
        return BOARD_BUSY;
    }
    if (s_marker_private.state == GATE_MARKER_STATE_BOUND && task_id == s_marker_private.task_id) {
        return BOARD_OK;
    }
    memset(&s_marker_private, 0, sizeof(s_marker_private));
    s_marker_private.state = GATE_MARKER_STATE_PREPARED;
    s_marker_private.task_id = task_id;
    s_marker_private.segment = env->segment;
    s_marker_private.config_generation = env->config_generation;
    s_marker_private.clock_generation = env->clock_generation;
    s_marker_private.adc_errors = env->adc_errors;
    s_marker_private.start_epoch = env->gate_epoch;
    s_marker_private.qualification = (env->power_qualified ? 1U : 0U) |
                                     (env->clock_qualified ? 2U : 0U) |
                                     (env->light_on ? 4U : 0U);
    s_marker_private.prepared_ms = HAL_GetTick();
    s_marker_private.results[0].valid = false;
    for (i = 1U; i < GATE_MARKER_MAX_POINTS; ++i) s_marker_private.results[i].valid = false;
    ++s_marker.prepare_requests;
    Marker_SyncObservation();
    if (value != NULL) *value = s_marker_private.segment;
    return BOARD_OK;
}

static uint32_t Marker_Outcome(board_result_t result, uint32_t requested, uint32_t scheduled)
{
    if (result == BOARD_OK && scheduled == requested) return GATE_MARKER_OUTCOME_SCHEDULED;
    if (scheduled != 0U && scheduled != requested) return GATE_MARKER_OUTCOME_PARTIAL;
    if (result == BOARD_EXPIRED) return GATE_MARKER_OUTCOME_EXPIRED;
    if (result == BOARD_CONFLICT) return GATE_MARKER_OUTCOME_CONFLICT;
    if (result == BOARD_BUSY) return GATE_MARKER_OUTCOME_BUSY;
    return GATE_MARKER_OUTCOME_FAILED;
}

static board_result_t Marker_Arm(uint32_t argument, uint32_t *value,
                                 const gate_marker_env_t *env)
{
    uint32_t point = argument & GATE_MARKER_ARM_POINT_MASK;
    uint32_t lead = (argument >> GATE_MARKER_ARM_LEAD_SHIFT) & GATE_MARKER_ARM_LEAD_MASK;
    uint32_t mask = (argument >> GATE_MARKER_ARM_CHANNEL_SHIFT) & 0xFFU;
    sample_clock_snapshot_t snapshot;
    uint64_t target_tick;
    uint64_t target_q8;
    uint32_t scheduled_mask = 0U;
    board_result_t result;
    gate_marker_result_t *entry;
    ++s_marker.arm_requests;
    if (point >= GATE_MARKER_MAX_POINTS || lead < BOARD_PULSE_LEAD_TICKS ||
        lead > BOARD_PULSE_MAX_FUTURE || (mask & GATE_MARKER_CHANNEL_CENTER) == 0U ||
        (mask & ~(GATE_MARKER_CHANNEL_EXIT | GATE_MARKER_CHANNEL_CENTER)) != 0U) {
        return BOARD_INVALID;
    }
    if (s_marker_private.state != GATE_MARKER_STATE_PREPARED) {
        if (s_marker_private.state == GATE_MARKER_STATE_INVALIDATED) return BOARD_EXPIRED;
        return BOARD_NOT_READY;
    }
    if (!Marker_EnvironmentMatches(env) || env->mode != (uint32_t)GATE_MODE_OFF) {
        Marker_Invalidate(GATE_MARKER_INVALID_CONDITION);
        return BOARD_EXPIRED;
    }
    entry = &s_marker_private.results[point];
    if (entry->valid) {
        if (entry->arm_argument != argument) return BOARD_CONFLICT;
        ++s_marker.duplicate_arms;
        if (value != NULL) *value = entry->outcome;
        return BOARD_OK;
    }
    if (!PulseOut_IsIdle()) {
        ++s_marker.busy;
        return BOARD_BUSY;
    }
    if (SampleClock_CaptureSnapshot(&snapshot, NULL, NULL) != BOARD_OK) {
        ++s_marker.arm_failed;
        return SampleClock_IsRunning() ? BOARD_BUSY : BOARD_NOT_READY;
    }
    target_tick = snapshot.ticks + (uint64_t)lead;
    if (target_tick > (UINT64_MAX >> SHOT_Q8_SHIFT)) {
        ++s_marker.arm_failed;
        return BOARD_INVALID;
    }
    target_q8 = target_tick << SHOT_Q8_SHIFT;
    if (mask == (GATE_MARKER_CHANNEL_EXIT | GATE_MARKER_CHANNEL_CENTER)) {
        result = PulseOut_SchedulePair(target_tick, target_tick, &scheduled_mask);
    } else {
        result = PulseOut_Schedule(PULSE_CENTER, target_tick);
        scheduled_mask = (result == BOARD_OK) ? GATE_MARKER_CHANNEL_CENTER : 0U;
    }
    if (result == BOARD_BUSY && scheduled_mask == 0U) {
        ++s_marker.busy;
        return BOARD_BUSY;
    }
    memset(entry, 0, sizeof(*entry));
    entry->valid = true;
    entry->arm_argument = argument;
    entry->point_index = point;
    entry->marker_seq = ++s_marker_private.marker_seq;
    entry->target_tick = (uint32_t)target_tick;
    entry->target_q8 = target_q8;
    entry->request_mask = mask;
    entry->scheduled_mask = scheduled_mask;
    entry->outcome = Marker_Outcome(result, mask, scheduled_mask);
    entry->schedule_result = (uint32_t)result;
    ++s_marker_private.point_count;
    if (entry->outcome == GATE_MARKER_OUTCOME_SCHEDULED) ++s_marker.scheduled;
    else if (entry->outcome == GATE_MARKER_OUTCOME_PARTIAL) ++s_marker.partial;
    else if (entry->outcome == GATE_MARKER_OUTCOME_EXPIRED) ++s_marker.expired;
    else if (entry->outcome == GATE_MARKER_OUTCOME_CONFLICT) ++s_marker.conflicts;
    else if (entry->outcome == GATE_MARKER_OUTCOME_FAILED) ++s_marker.arm_failed;
    s_marker.last_point = point;
    s_marker.last_outcome = entry->outcome;
    s_marker.last_request_mask = mask;
    s_marker.last_scheduled_mask = scheduled_mask;
    s_marker.last_target_tick = entry->target_tick;
    s_marker.last_target_q8 = target_q8;
    Marker_SyncObservation();
    if (value != NULL) *value = entry->outcome;
    return BOARD_OK;
}

static board_result_t Marker_Read(uint32_t argument, uint32_t *value)
{
    uint32_t field = argument & GATE_MARKER_READ_FIELD_MASK;
    uint32_t point = (argument >> GATE_MARKER_READ_POINT_SHIFT) & 0xFFU;
    const gate_marker_result_t *entry;
    if (value == NULL) return BOARD_INVALID;
    if (field >= GATE_MARKER_FIELD_MARKER_SEQ) {
        if (point >= GATE_MARKER_MAX_POINTS) return BOARD_INVALID;
        entry = &s_marker_private.results[point];
        if (s_marker_private.state == GATE_MARKER_STATE_IDLE) return BOARD_NOT_READY;
        if (!entry->valid) return BOARD_NOT_READY;
        switch (field) {
        case GATE_MARKER_FIELD_MARKER_SEQ: *value = entry->marker_seq; break;
        case GATE_MARKER_FIELD_TARGET_Q8_LOW: *value = (uint32_t)entry->target_q8; break;
        case GATE_MARKER_FIELD_TARGET_Q8_HIGH: *value = (uint32_t)(entry->target_q8 >> 32U); break;
        case GATE_MARKER_FIELD_REQUEST_MASK: *value = entry->request_mask; break;
        case GATE_MARKER_FIELD_SCHEDULED_MASK: *value = entry->scheduled_mask; break;
        case GATE_MARKER_FIELD_OUTCOME: *value = entry->outcome; break;
        case GATE_MARKER_FIELD_TARGET_TICK_LOW: *value = entry->target_tick; break;
        case GATE_MARKER_FIELD_SCHEDULE_RESULT: *value = entry->schedule_result; break;
        case GATE_MARKER_FIELD_ARM_ARGUMENT: *value = entry->arm_argument; break;
        default: return BOARD_INVALID;
        }
        return BOARD_OK;
    }
    if (s_marker_private.state == GATE_MARKER_STATE_IDLE) {
        if (field == GATE_MARKER_FIELD_STATE) { *value = 0U; return BOARD_OK; }
        return BOARD_NOT_READY;
    }
    switch (field) {
    case GATE_MARKER_FIELD_TASK_ID: *value = s_marker_private.task_id; break;
    case GATE_MARKER_FIELD_SOURCE_SEGMENT: *value = s_marker_private.segment; break;
    case GATE_MARKER_FIELD_CONFIG_GENERATION: *value = s_marker_private.config_generation; break;
    case GATE_MARKER_FIELD_CLOCK_GENERATION: *value = s_marker_private.clock_generation; break;
    case GATE_MARKER_FIELD_STATE: *value = (uint32_t)s_marker_private.state; break;
    case GATE_MARKER_FIELD_BOUND_EPOCH: *value = s_marker_private.bound_epoch; break;
    case GATE_MARKER_FIELD_START_EPOCH: *value = s_marker_private.start_epoch; break;
    case GATE_MARKER_FIELD_POINT_COUNT: *value = s_marker_private.point_count; break;
    case GATE_MARKER_FIELD_INVALID_REASON: *value = s_marker_private.invalid_reason; break;
    case GATE_MARKER_FIELD_QUALIFICATION: *value = s_marker_private.qualification; break;
    default: return BOARD_INVALID;
    }
    return BOARD_OK;
}

static board_result_t Marker_Cancel(uint32_t task_id, uint32_t *value)
{
    if (task_id == 0U) return BOARD_INVALID;
    if (s_marker_private.state == GATE_MARKER_STATE_IDLE) return BOARD_NOT_READY;
    if (task_id != s_marker_private.task_id) return BOARD_CONFLICT;
    if (s_marker_private.state == GATE_MARKER_STATE_INVALIDATED) {
        if (value != NULL) *value = s_marker_private.invalid_reason;
        return BOARD_OK;
    }
    if (s_marker_private.state == GATE_MARKER_STATE_BOUND) return BOARD_CONFLICT;
    ++s_marker.cancels;
    Marker_Invalidate(GATE_MARKER_INVALID_CANCELLED);
    if (value != NULL) *value = s_marker_private.invalid_reason;
    return BOARD_OK;
}

static board_result_t Marker_Bind(uint32_t epoch, uint32_t *value,
                                  const gate_marker_env_t *env)
{
    if (epoch == 0U) return BOARD_INVALID;
    if (s_marker_private.state == GATE_MARKER_STATE_IDLE) return BOARD_NOT_READY;
    if (s_marker_private.state == GATE_MARKER_STATE_BOUND) {
        return (s_marker_private.bound_epoch == epoch) ? BOARD_OK : BOARD_CONFLICT;
    }
    if (s_marker_private.state != GATE_MARKER_STATE_AWAIT_BIND) return BOARD_NOT_READY;
    if (env == NULL || env->mode != (uint32_t)GATE_MODE_SHADOW ||
        env->gate_epoch != epoch || env->report_epoch != epoch) {
        return BOARD_NOT_READY;
    }
    if (!Marker_EnvironmentMatches(env) || !PulseOut_IsIdle()) {
        Marker_Invalidate(GATE_MARKER_INVALID_CONDITION);
        return BOARD_EXPIRED;
    }
    s_marker_private.state = GATE_MARKER_STATE_BOUND;
    s_marker_private.bound_epoch = epoch;
    s_marker_private.invalid_reason = GATE_MARKER_INVALID_NONE;
    ++s_marker.binds;
    Marker_SyncObservation();
    if (value != NULL) *value = epoch;
    return BOARD_OK;
}

board_result_t GateMarker_Control(uint8_t opcode, uint32_t argument, uint32_t *value,
                                  const gate_marker_env_t *env)
{
    switch (opcode) {
    case CAL_CONTROL_MARKER_CAPABILITY:
        if (argument != 0U) return BOARD_INVALID;
        if (value != NULL) *value = GATE_MARKER_CAPABILITIES;
        return BOARD_OK;
    case CAL_CONTROL_MARKER_PREPARE:
        return Marker_Prepare(argument, value, env);
    case CAL_CONTROL_MARKER_ARM:
        return Marker_Arm(argument, value, env);
    case CAL_CONTROL_MARKER_READ:
        return Marker_Read(argument, value);
    case CAL_CONTROL_MARKER_CANCEL:
        return Marker_Cancel(argument, value);
    case CAL_CONTROL_MARKER_BIND:
        return Marker_Bind(argument, value, env);
    default:
        return BOARD_INVALID;
    }
}
