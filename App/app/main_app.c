#include "main_app.h"
#include <string.h>
#include "adc_stream.h"
#include "analog_out.h"
#include "board_led.h"
#include "can_raw.h"
#include "shot_report.h"
#include "emitter_pwm.h"
#include "power_monitor.h"
#include "pulse_out.h"
#include "sample_clock.h"
#include "startup_cal.h"
#include "highpass_cal.h"
#include "startup_config.h"
#include "cal_store.h"
#include "calibration_record.h"
#include "cal_control.h"
#include "gate_app.h"
#include "gate_detector.h"
#include "gate_marker.h"
#include "gate_profile_store.h"
#include "gate_package.h"

typedef union {
    gate_package_t package;
    calibration_record_t legacy;
} app_stored_payload_t;

typedef enum {
    APP_DIAG_NONE = 0,
    APP_DIAG_SUPPLY,
    APP_DIAG_VERIFY,
    APP_DIAG_ANALOG,
    APP_DIAG_USER
} app_diag_owner_t;
typedef struct {
    bool initialized;
    volatile uint32_t tick_pending;
    startup_config_t config;
    uint32_t last_loop_cycles, started_ms, stage_ms, next_diag_ms;
    uint32_t task_started_ms, supply_good_ms, supply_low, supply_high;
    uint32_t reference[STARTUP_REFERENCE_FRAMES_MAX], reference_count;
    uint32_t boot_ms, boot_samples, boot_errors, boot_segment;
    uint32_t source, failure_faults;
    bool supply_started, task_started, task_expired, auto_cal, skip_analog;
    bool formal_requested, frontend_started, stream_requested;
    bool light_output_started;
    bool hp_active, hp_edge_started;
    uint32_t hp_started_ms, hp_return_stage;
    uint32_t hp_stream_errors, hp_failure;
    startup_cal_result_t hp_precondition;
    app_stored_payload_t stored;
    bool store_pending, store_stop_requested, store_comm_abort;
    uint32_t store_started_ms;
    uint32_t frontend_started_ms;
    bool clock_requested, boot_started, boot_complete;
    bool restart_after_stop, recheck_after_maintenance, startup_complete;
    bool diag_done, user_diagnostic_running;
    app_diag_owner_t diag_owner;
    adc_diagnostic_t diagnostic;
} main_app_private_t;
static main_app_private_t s_app_private;
volatile main_app_metrics_t s_app;
const char g_firmware_version[] __attribute__((section(".firmware_info"), used)) = "0.7.4-clock-origin";
const char g_firmware_build[] __attribute__((section(".firmware_info"), used)) = __DATE__ " " __TIME__;
static bool App_PayloadAccept(const void *payload,uint32_t length)
{
    if(payload==NULL)return false;
    if(length==sizeof(calibration_record_t)&&CalRecord_Validate((const calibration_record_t *)payload))
        return true;
    return length==sizeof(gate_package_t)&&GatePackage_Validate((const gate_package_t *)payload);
}
static void App_ReloadStored(void)
{
    uint32_t length=0U;
    bool ok=CalStore_LoadPayload(&s_app_private.stored,sizeof(s_app_private.stored),&length,App_PayloadAccept);
    s_app.stored_record_valid=0U;s_app.stored_record_applied=0U;
    s_gatecal.stored_profile_valid=0U;s_gatecal.stored_optical_valid=0U;s_gatecal.stored_sequence=0U;
    if(!ok){GateApp_UpdateCalMetrics();return;}
    if(length==sizeof(calibration_record_t)) {
        calibration_record_t legacy=s_app_private.stored.legacy;
        memset((void *)&s_app_private.stored.package,0,sizeof(s_app_private.stored.package));
        s_app_private.stored.package.schema=GATE_PACKAGE_SCHEMA;
        s_app_private.stored.package.size=(uint32_t)sizeof(gate_package_t);
        s_app_private.stored.package.flags=GATE_PACKAGE_FLAGS_OPTICAL;
        s_app_private.stored.package.optical=legacy;
        s_app.stored_record_valid=1U;
        s_gatecal.stored_optical_valid=1U;
    } else {
        gate_package_t *pkg=&s_app_private.stored.package;
        if((pkg->flags&GATE_PACKAGE_FLAGS_OPTICAL)!=0U) {
            s_app.stored_record_valid=1U;
            s_gatecal.stored_optical_valid=1U;
        }
        if((pkg->flags&GATE_PACKAGE_FLAGS_PROFILE)!=0U) {
            gate_profile_store_error_t err=GATE_STORE_OK;
            if(GateProfileStore_Adopt(&pkg->profile,GATE_PROFILE_SOURCE_FLASH,&err)) {
                s_gatecal.stored_profile_valid=1U;
                GateApp_OnProfileChanged();
            }
        }
    }
    s_gatecal.stored_sequence=s_store.sequence;
    GateApp_UpdateCalMetrics();
}
static bool App_CaptureOpticalRecord(calibration_record_t *r)
{
    *r=(calibration_record_t){.schema=CAL_RECORD_SCHEMA_CURRENT,.size=(uint32_t)sizeof(*r),
                              .sample_hz=BOARD_SAMPLE_HZ,.channel=BOARD_ADC_STREAM_NUMBER};
    return StartupCal_GetResultForPhase(STARTUP_CAL_DARK,&r->dark)&&
           StartupCal_GetResultForPhase(STARTUP_CAL_LIGHT,&r->light)&&
           HpCal_GetResult(HPCAL_LIGHT_ON,&r->forward)&&HpCal_GetResult(HPCAL_LIGHT_OFF,&r->reverse)&&
           CalRecord_Validate(r);
}
static bool App_BuildPackage(bool require_optical,bool require_profile)
{
    gate_package_t *pkg=&s_app_private.stored.package;
    memset(pkg,0,sizeof(*pkg));
    pkg->schema=GATE_PACKAGE_SCHEMA;
    pkg->size=(uint32_t)sizeof(gate_package_t);
    if(require_optical) {
        if(!App_CaptureOpticalRecord(&pkg->optical))return false;
        pkg->flags|=GATE_PACKAGE_FLAGS_OPTICAL;
    } else {
        calibration_record_t candidate;
        if(App_CaptureOpticalRecord(&candidate)) {
            pkg->optical=candidate;
            pkg->flags|=GATE_PACKAGE_FLAGS_OPTICAL;
        }
    }
    gate_profile_t profile;
    if(GateProfileStore_BuildPackage(&profile)) {
        pkg->profile=profile;
        pkg->flags|=GATE_PACKAGE_FLAGS_PROFILE;
    } else if(require_profile) return false;
    if(pkg->flags==0U)return false;
    return GatePackage_Validate(pkg);
}

static void App_SetStage(app_startup_stage_t stage)
{
    if (s_app.startup_stage != (uint32_t)stage) {
        if (stage == APP_START_FAULT) {
            if(GateApp_IsOccupying()||s_gate.mode!=GATE_MODE_OFF)GateApp_LeaveMeasurement(true);
            if(s_app_private.store_pending){CalStore_Cancel();s_app_private.store_pending=false;App_ReloadStored();}
            s_app_private.auto_cal = false;
            s_app_private.hp_active = false;
            s_app.calibration_active = 0U;
            HpCal_Cancel(HPCAL_REASON_CONDITION);
            EmitterPwm_Disable();
            s_app.analog_ready = s_app.dark_cal_valid = s_app.light_cal_valid = 0U;
            if (StartupCal_GetStatus() != STARTUP_CAL_FAILED)
                StartupCal_Cancel(STARTUP_CAL_REASON_CONDITION);
        }
        s_app.startup_stage = (uint32_t)stage;
        s_app_private.stage_ms = HAL_GetTick();
        if(stage==APP_START_RAW&&!s_app_private.auto_cal&&s_app.boot_status==1U&&
           !s_app_private.startup_complete) {
            s_app_private.startup_complete=true;
            s_app.startup_elapsed_ms=HAL_GetTick()-s_app_private.started_ms;
        }
    }
}
static void App_Failure(uint32_t fault, uint32_t reason)
{
    s_app_private.failure_faults |= fault;
    if (s_app.failure_reason == 0U) {
        s_app.failure_stage = s_app.startup_stage;
        s_app.failure_phase = s_app.calibration_phase;
        s_app.failure_reason = reason;
    }
}
static bool App_LocalConfigured(void)
{
    return (s_app.config_faults & BOARD_CONFIG_ACQUISITION) == 0U;
}
static bool App_GateQualified(void)
{
    return s_app_private.initialized && s_app_private.startup_complete &&
        s_app.startup_stage == APP_START_READY && s_app.calibration_active == 0U &&
        s_app_private.diag_owner == APP_DIAG_NONE && !s_app_private.store_pending &&
        !s_app_private.hp_active && PowerMonitor_IsQualified() && AdcStream_IsRunning() &&
        AdcStream_FrontendReady() && (s_app.analog_ready != 0U) &&
        (s_app.light_cal_valid != 0U) && EmitterPwm_IsEnabled() &&
        (s_emitter.enabled != 0U) && s_emitter.high_us == s_emitter.period_us &&
        (s_app.boot_status == 1U) && (s_app.config_faults & BOARD_CONFIG_ACQUISITION) == 0U;
}
static board_result_t App_GateEpochSet(uint32_t epoch)
{
    if(epoch==0U)return BOARD_INVALID;
    if(!s_app_private.startup_complete||
       (s_app.startup_stage!=APP_START_READY&&s_app.startup_stage!=APP_START_RAW&&
        s_app.startup_stage!=APP_START_STOPPED))return BOARD_NOT_READY;
    if(s_gate.mode==GATE_MODE_ACTIVE)return BOARD_BUSY;
    if(!PulseOut_IsIdle()||!ShotReport_IsIdle()||!CanRaw_TxIdle())return BOARD_BUSY;
    return GateApp_SetEpoch(epoch);
}
/* 旧0x20维护探测必须经GateApp建立探测会话；检测OFF且无活动检测时允许。 */
static board_result_t App_ProbeEpoch(uint32_t epoch)
{
    if(epoch==0U||s_gate.mode!=GATE_MODE_OFF||s_gate.detector_ready!=0U)return BOARD_BUSY;
    return App_GateEpochSet(epoch);
}
static void App_Invalidate(void);
static board_result_t App_GateProfileSave(void)
{
    if(s_app_private.hp_active||s_app_private.store_pending||!PulseOut_IsIdle()||!ShotReport_IsIdle()||
       s_app_private.diag_owner!=APP_DIAG_NONE||s_app.measurement_ready!=0U||
       GateMarker_IsActive())return BOARD_BUSY;
    if(!s_app_private.startup_complete||
       (s_app.startup_stage!=APP_START_READY&&s_app.startup_stage!=APP_START_RAW))
        return BOARD_NOT_READY;
    if(!AdcStream_IsRunning()||!PowerMonitor_IsQualified())return BOARD_NOT_READY;
    GateApp_LeaveMeasurement(true);
    if(!App_BuildPackage(false,true)||
       (s_app_private.stored.package.flags&GATE_PACKAGE_FLAGS_PROFILE)==0U)
        return BOARD_NOT_READY;
    App_Invalidate();
    s_app_private.store_pending=true;
    s_app_private.store_stop_requested=false;
    s_app_private.store_comm_abort=false;
    s_app_private.store_started_ms=HAL_GetTick();
    s_app.calibration_active=1U;
    s_app.stored_record_applied=0U;
    App_SetStage(APP_START_STORE_STOP);
    return BOARD_OK;
}
static uint32_t App_StreamErrors(void)
{
    return s_adc.overruns + s_adc.dma_errors + s_adc.clock_errors + s_adc.read_dropped;
}
static void App_MarkerEnv(gate_marker_env_t *env)
{
    memset(env, 0, sizeof(*env));
    env->qualified = App_GateQualified();
    env->startup_ready = s_app.startup_stage == APP_START_READY;
    env->calibration_active = s_app.calibration_active != 0U;
    env->store_pending = s_app_private.store_pending;
    env->hp_active = s_app_private.hp_active;
    env->diag_active = s_app_private.diag_owner != APP_DIAG_NONE;
    env->light_on = EmitterPwm_IsEnabled();
    env->gate_occupying = GateApp_IsOccupying();
    env->detector_has_work = GateDetector_HasWork();
    env->pending_outputs = s_gate.pending_outputs;
    env->power_qualified = PowerMonitor_IsQualified();
    env->clock_qualified = SampleClock_IsQualified();
    env->mode = s_gate.mode;
    env->gate_epoch = s_gate.epoch;
    env->report_epoch = s_shot_report.epoch;
    env->segment = s_adc.segment;
    env->config_generation = s_app.config_generation;
    env->clock_generation = SampleClock_Generation();
    env->adc_errors = App_StreamErrors();
}
static void App_InvalidateCalibration(void)
{
    if(GateApp_IsOccupying()||s_gate.mode!=GATE_MODE_OFF)GateApp_LeaveMeasurement(true);
    s_app.stored_record_applied=0U;
    if(s_app_private.store_pending){CalStore_Cancel();App_ReloadStored();}
    s_app_private.store_pending=false;
    HpCal_Cancel(HPCAL_REASON_CONDITION);
    s_app_private.hp_active = false;
    s_app.calibration_active = 0U;
    StartupCal_Cancel(STARTUP_CAL_REASON_CONDITION);
    s_app.dark_cal_valid = s_app.light_cal_valid = s_app.analog_ready = 0U;
    s_app_private.auto_cal = false;
}
static void App_Invalidate(void)
{
    App_InvalidateCalibration();
    s_app_private.boot_started = s_app_private.boot_complete = false;
    s_app.boot_status = 0U;
}
static bool App_ReadConfig(void)
{
    startup_config_t config = s_startup_config;
    if (!StartupConfig_Validate(&config))
        return false;
    s_app_private.config = config;
    ++s_app.config_generation;
    return true;
}
static void App_ResetSupply(void)
{
    s_app_private.supply_started = false;
    s_app_private.supply_low = UINT32_MAX;
    s_app_private.supply_high = 0U;
    s_app_private.next_diag_ms = HAL_GetTick();
}
static void App_NewTask(uint32_t source)
{
    s_app_private.task_started = false;
    s_app_private.task_expired = false;
    s_app_private.auto_cal = true;
    s_app_private.hp_active = false;
    HpCal_Cancel(HPCAL_REASON_CONDITION);
    s_app_private.skip_analog = false;
    s_app_private.reference_count = 0U;
    s_app_private.source = source;
    s_app.calibration_source = source;
    s_app.analog_check_faults = s_app.dark_cal_done = 0U;
    s_app.calibration_phase = STARTUP_CAL_DARK;
    s_app_private.light_output_started = false;
    s_app_private.frontend_started = false;
    s_app_private.failure_faults &= ~(APP_FAULT_TASK_TIMEOUT | APP_FAULT_EMITTER | APP_FAULT_HIGHPASS);
    StartupCal_Cancel(STARTUP_CAL_REASON_CONDITION);
    s_app.analog_ready = s_app.dark_cal_valid = s_app.light_cal_valid = 0U;
}
static startup_cal_context_t App_CalContext(void)
{
    return (startup_cal_context_t){.source = s_app_private.source,
                                   .segment = s_adc.segment,
                                   .config_generation = s_app.config_generation,
                                   .power_generation = s_power.generation,
                                   .adc_generation = s_adc.calibrations,
                                   .vdda_mv = s_app.vdda_mv,
                                   .reference_mv = s_app.reference_mv,
                                   .sample_hz = BOARD_SAMPLE_HZ,
                                   .resolution_bits = BOARD_ADC_RESOLUTION_BITS,
                                   .oversampling_ratio = BOARD_ADC_OVERSAMPLING_RATIO,
                                   .oversampling_shift = BOARD_ADC_OVERSAMPLING_SHIFT,
                                   .sample_cycles_x10 = BOARD_ADC_SAMPLE_CYCLES_X10,
                                   .channel = BOARD_ADC_STREAM_NUMBER,
                                   .differential = 1U,
                                   .zero_code = BOARD_ADC_ZERO_CODE,
                                   .phase = s_app.calibration_phase,
                                   .emitter_enabled = EmitterPwm_IsEnabled() ? 1U : 0U,
                                   .emitter_period_us = s_emitter.enabled ? s_emitter.period_us : 0U,
                                   .emitter_high_us = s_emitter.enabled ? s_emitter.high_us : 0U};
}
static void App_Stats(const driver_sample_stats_t *stats, void *context)
{
    (void)context;
    StartupCal_AddStats(stats);
    HpCal_AddStats(stats);
}
static void App_Samples(uint64_t first, uint32_t segment, uint32_t count,
                        uint64_t first_trigger_tick, const uint16_t *samples, void *context)
{
    (void)context;
    GateApp_OnSamples(first, segment, count, first_trigger_tick, samples);
}

static bool App_RequestDiagnostic(app_diag_owner_t owner, uint32_t mask)
{
    if ((s_app_private.diag_owner != APP_DIAG_NONE) ||
        !Board_DeadlineReached(HAL_GetTick(), s_app_private.next_diag_ms))
        return false;
    board_result_t result = (owner == APP_DIAG_ANALOG && s_app.calibration_phase == STARTUP_CAL_LIGHT &&
                             s_app_private.auto_cal)
                                ? AdcStream_DiagnosticRequestIlluminated(mask)
                                : AdcStream_DiagnosticRequest(mask);
    if (result != BOARD_OK)
        return false;
    s_app_private.diag_owner = owner;
    s_app_private.diag_done = false;
    return true;
}
static bool App_CommonModeInRange(const adc_diagnostic_t *d)
{
    /* 两个单端通道为时分诊断，只能检查低速工况；保守地用各自极值包络。 */
    if ((d->vdda_mv < s_app_private.config.vdda_min_mv) ||
        (d->vdda_mv > s_app_private.config.vdda_max_mv))
        return false;
    uint32_t center = BOARD_ADC_MAX_CODE * d->vdda_mv;
    uint32_t margin = BOARD_ADC_FULL_SPAN * BOARD_ADC_COMMON_MODE_MV;
    uint32_t low = (d->minimum[ADC_DIAGNOSTIC_INDEX_CH5] + d->minimum[ADC_DIAGNOSTIC_INDEX_CH6]) * d->vdda_mv;
    uint32_t high = (d->maximum[ADC_DIAGNOSTIC_INDEX_CH5] + d->maximum[ADC_DIAGNOSTIC_INDEX_CH6]) * d->vdda_mv;
    return (low + margin >= center) && (high <= center + margin);
}
static void App_PollDiagnostic(void)
{
    adc_diagnostic_t d;
    if (AdcStream_DiagnosticPoll(&d) != BOARD_OK)
        return;
    uint32_t now = HAL_GetTick();
    s_app.diag_requested_mask = d.channel_mask;
    s_app.diag_valid_mask = d.completed_mask & ~d.pending_mask;
    s_app.diag_ms = now;
    if ((s_app.diag_valid_mask & ADC_DIAGNOSTIC_CH5) != 0U) {
        s_app.diag_ch5 = d.sample[ADC_DIAGNOSTIC_INDEX_CH5];
    }
    if ((s_app.diag_valid_mask & ADC_DIAGNOSTIC_CH6) != 0U) {
        s_app.diag_ch6 = d.sample[ADC_DIAGNOSTIC_INDEX_CH6];
    }
    if ((s_app.diag_valid_mask & ADC_DIAGNOSTIC_CH8) != 0U) {
        s_app.diag_ch8 = d.sample[ADC_DIAGNOSTIC_INDEX_CH8];
    }
    if ((s_app.diag_valid_mask & ADC_DIAGNOSTIC_VREFINT) != 0U) {
        s_app.diag_vrefint = d.sample[ADC_DIAGNOSTIC_INDEX_VREFINT];
    }
    if ((s_app.diag_valid_mask & ADC_DIAGNOSTIC_DIFF5) != 0U) {
        s_app.diag_diff5 = d.sample[ADC_DIAGNOSTIC_INDEX_DIFF5];
        s_app.diag_diff_uv = (int32_t)(((int64_t)d.sample[ADC_DIAGNOSTIC_INDEX_DIFF5] -
                                       (int64_t)BOARD_ADC_ZERO_CODE) *
                                      (d.vdda_mv != 0U ? d.vdda_mv : s_app.vdda_mv) *
                                      BOARD_UV_PER_MV / BOARD_ADC_HALF_SPAN);
    }
    if ((s_app.diag_valid_mask & (ADC_DIAGNOSTIC_CH5 | ADC_DIAGNOSTIC_CH6 | ADC_DIAGNOSTIC_VREFINT)) ==
        (ADC_DIAGNOSTIC_CH5 | ADC_DIAGNOSTIC_CH6 | ADC_DIAGNOSTIC_VREFINT)) {
        s_app.common_mode_mv = ((d.sample[ADC_DIAGNOSTIC_INDEX_CH5] + d.sample[ADC_DIAGNOSTIC_INDEX_CH6]) *
                                d.vdda_mv + BOARD_ADC_MAX_CODE) / BOARD_ADC_FULL_SPAN;
        s_app.common_mode_ok = App_CommonModeInRange(&d) ? 1U : 0U;
    }
    s_app.diag_result = (uint32_t)d.result;
    if (s_app_private.diag_owner == APP_DIAG_USER) {
        s_app_private.diag_owner = APP_DIAG_NONE;
        if (s_app_private.user_diagnostic_running)
            s_app_private.recheck_after_maintenance = true;
        else {
            App_ResetSupply();
            App_SetStage(APP_START_SUPPLY);
        }
    } else if (s_app_private.diag_owner != APP_DIAG_NONE) {
        s_app_private.diagnostic = d;
        s_app_private.diag_done = true;
    }
}
static bool App_VoltageInRange(const adc_diagnostic_t *d)
{
    s_app.vdda_mv = d->vdda_mv;
    return (d->result == BOARD_OK) && (d->pending_mask == 0U) &&
           (d->vdda_mv >= s_app_private.config.vdda_min_mv) &&
           (d->vdda_mv <= s_app_private.config.vdda_max_mv);
}
static void App_SupplyService(bool verify)
{
    uint32_t now = HAL_GetTick();
    if (s_app_private.diag_done) {
        bool good = App_VoltageInRange(&s_app_private.diagnostic);
        s_app_private.diag_done = false;
        s_app_private.diag_owner = APP_DIAG_NONE;
        s_app_private.next_diag_ms = now + s_app_private.config.supply_poll_ms;
        if (good && verify) {
            uint32_t previous = s_power.vdda_mv, current = s_app.vdda_mv;
            if ((current > previous ? current - previous : previous - current) <=
                s_app_private.config.vdda_span_mv) {
                PowerMonitor_SetVoltage(current, true);
                PowerMonitor_Booster(false);
                App_SetStage(APP_START_FRONTEND);
                return;
            }
        }
        if (!good) {
            App_ResetSupply();
            PowerMonitor_SetVoltage(s_app.vdda_mv, false);
        } else {
            if (!s_app_private.supply_started) {
                s_app_private.supply_started = true;
                s_app_private.supply_good_ms = now;
                s_app_private.supply_low = s_app_private.supply_high = s_app.vdda_mv;
            }
            if (s_app.vdda_mv < s_app_private.supply_low)
                s_app_private.supply_low = s_app.vdda_mv;
            if (s_app.vdda_mv > s_app_private.supply_high)
                s_app_private.supply_high = s_app.vdda_mv;
            if ((s_app_private.supply_high - s_app_private.supply_low) > s_app_private.config.vdda_span_mv) {
                s_app_private.supply_good_ms = now;
                s_app_private.supply_low = s_app_private.supply_high = s_app.vdda_mv;
            } else if ((now - s_app_private.supply_good_ms) >= s_app_private.config.vdda_stable_ms) {
                /* 先实测确认电源，再按当前电源正式校准，不能把前端RC当ADC等待条件。 */
                PowerMonitor_SetVoltage(s_app.vdda_mv, true);
                PowerMonitor_Booster(false);
                s_app_private.formal_requested = false;
                App_SetStage(APP_START_FORMAL_CAL);
                return;
            }
        }
        if (verify) {
            App_ResetSupply();
            App_SetStage(APP_START_SUPPLY);
        }
        s_app_private.next_diag_ms = now + s_app_private.config.supply_poll_ms;
    }
    (void)App_RequestDiagnostic(verify ? APP_DIAG_VERIFY : APP_DIAG_SUPPLY, ADC_DIAGNOSTIC_VREFINT);
}
static void App_AnalogService(void)
{
    uint32_t now = HAL_GetTick();
    if (s_app_private.diag_done) {
        const adc_diagnostic_t *d = &s_app_private.diagnostic;
        bool good = App_VoltageInRange(d);
        uint32_t reference = (d->sample[ADC_DIAGNOSTIC_INDEX_CH5] * d->vdda_mv + BOARD_ADC_MAX_CODE / 2U) /
                             BOARD_ADC_MAX_CODE;
        uint32_t half = d->vdda_mv / 2U, i, low = UINT32_MAX, high = 0U;
        uint32_t checks = 0U;
        uint32_t supply_previous = s_power.vdda_mv;
        s_app_private.diag_done = false;
        s_app_private.diag_owner = APP_DIAG_NONE;
        s_app_private.next_diag_ms = now + s_app_private.config.analog_poll_ms;
        if (!good ||
            ((d->vdda_mv > supply_previous ? d->vdda_mv - supply_previous : supply_previous - d->vdda_mv) >
             s_app_private.config.vdda_span_mv)) {
            PowerMonitor_SetVoltage(d->vdda_mv, false);
            if (s_app.calibration_phase == STARTUP_CAL_LIGHT) {
                EmitterPwm_Disable();
                App_InvalidateCalibration();
                s_app_private.skip_analog = true;
            }
            s_app.analog_ready = 0U;
            s_app_private.reference_count = 0U;
            App_ResetSupply();
            App_SetStage(APP_START_SUPPLY);
            return;
        }
        s_app.reference_mv = reference;
        if ((reference > half ? reference - half : half - reference) >
            s_app_private.config.reference_tolerance_mv)
            checks |= APP_ANALOG_REFERENCE_RANGE;
        for (i = ADC_DIAGNOSTIC_INDEX_CH5; i <= ADC_DIAGNOSTIC_INDEX_CH6; ++i)
            if ((d->minimum[i] < s_app_private.config.clip_low) ||
                (d->maximum[i] > s_app_private.config.clip_high))
                checks |= APP_ANALOG_INPUT_RANGE;
        if (!App_CommonModeInRange(d))
            checks |= APP_ANALOG_COMMON_MODE;
        if ((d->minimum[ADC_DIAGNOSTIC_INDEX_DIFF5] < s_app_private.config.clip_low) ||
            (d->maximum[ADC_DIAGNOSTIC_INDEX_DIFF5] > s_app_private.config.clip_high))
            checks |= APP_ANALOG_DIFF_RANGE;
        if (checks != 0U)
            s_app_private.reference_count = 0U;
        else {
            uint32_t n = s_app_private.config.reference_frames;
            if (s_app_private.reference_count < n)
                s_app_private.reference[s_app_private.reference_count++] = reference;
            else {
                for (i = 1U; i < n; ++i)
                    s_app_private.reference[i - 1U] = s_app_private.reference[i];
                s_app_private.reference[n - 1U] = reference;
            }
            for (i = 0U; i < s_app_private.reference_count; ++i) {
                if (s_app_private.reference[i] < low)
                    low = s_app_private.reference[i];
                if (s_app_private.reference[i] > high)
                    high = s_app_private.reference[i];
            }
        }
        if ((s_app_private.reference_count != s_app_private.config.reference_frames) ||
            ((high - low) > s_app_private.config.reference_span_mv))
            checks |= APP_ANALOG_REFERENCE_UNSTABLE;
        s_app.analog_check_faults = checks;
        if (checks == 0U) {
            s_app.analog_ready = 1U;
            s_app_private.clock_requested = false;
            App_SetStage(APP_START_CLOCK);
            return;
        }
    }
    (void)App_RequestDiagnostic(APP_DIAG_ANALOG, ADC_DIAGNOSTIC_FRONTEND);
}
static void App_TimeoutService(uint32_t now)
{
    if (s_app_private.auto_cal && s_app_private.task_started && !s_app_private.task_expired &&
        ((now - s_app_private.task_started_ms) >= s_app_private.config.task_timeout_ms)) {
        s_app_private.task_expired = true;
        s_app_private.auto_cal = false;
        s_app_private.skip_analog = true;
        StartupCal_Fail(STARTUP_CAL_REASON_TIMEOUT);
        App_Failure(APP_FAULT_TASK_TIMEOUT, STARTUP_CAL_REASON_TIMEOUT);
        if (s_app.calibration_phase == STARTUP_CAL_LIGHT)
            EmitterPwm_Disable();
        if (s_app_private.diag_owner == APP_DIAG_ANALOG)
            (void)AdcStream_CancelDiagnostic();
    }
}
board_result_t App_HighpassRequest(bool empty_confirmed, uint32_t source, uint32_t *job_id)
{
    if (!empty_confirmed || job_id == NULL || source < 1U || source > 2U) return BOARD_INVALID;
    if (s_app_private.hp_active || s_app_private.store_pending || s_app_private.diag_owner != APP_DIAG_NONE ||
        s_app.measurement_ready!=0U || !PulseOut_IsIdle() || !ShotReport_IsIdle() ||
        GateMarker_IsActive()) return BOARD_BUSY;
    if (!s_app_private.startup_complete ||
        (s_app.startup_stage != APP_START_READY && s_app.startup_stage != APP_START_RAW) ||
        !PowerMonitor_IsQualified() || !AdcStream_FrontendReady() || !AdcStream_IsRunning() ||
        s_app.boot_status != 1U || !EmitterPwm_IsEnabled() || s_emitter.high_us != s_emitter.period_us)
        return BOARD_NOT_READY;
    hpcal_config_t config = s_hpcal_config;
    startup_cal_context_t c = App_CalContext();
    if (!HpCal_Begin(&config, &c)) return BOARD_INVALID;
    GateApp_LeaveMeasurement(true);
    s_app_private.hp_return_stage = s_app.startup_stage;
    s_app_private.hp_started_ms = HAL_GetTick();
    s_app_private.auto_cal = false;
    s_app_private.hp_active = true;
    s_app.stored_record_applied=0U;
    s_app.calibration_active = 1U;
    s_app.calibration_request_source = source;
    s_app.calibration_job_ms = 0U;
    s_app_private.hp_edge_started = false;
    s_app_private.hp_stream_errors = App_StreamErrors();
    s_app_private.hp_failure = 0U;
    s_app_private.failure_faults &= ~APP_FAULT_HIGHPASS;
    s_app_private.light_output_started = false;
    if (!StartupCal_Request(&s_app_private.config, &c, true, HAL_GetTick())) {
        s_app_private.hp_active = false;
        s_app.calibration_active = 0U;
        HpCal_Cancel(HPCAL_REASON_CONDITION);
        return BOARD_INVALID;
    }
    *job_id = s_hpcal.job_id;
    App_SetStage(APP_START_HP_PRECHECK);
    return BOARD_OK;
}
board_result_t App_HighpassCancel(uint32_t job_id)
{
    if (job_id == 0U || job_id != s_hpcal.job_id) return BOARD_EXPIRED;
    if(s_app_private.store_pending) {
        CalStore_Cancel();s_app_private.store_pending=false;s_app.calibration_active=0U;
        App_ReloadStored();EmitterPwm_Disable();App_SetStage(APP_START_STOPPED);return BOARD_OK;
    }
    if (!s_app_private.hp_active) return BOARD_NOT_READY;
    App_InvalidateCalibration();
    HpCal_Cancel(HPCAL_REASON_CANCELLED);
    StartupCal_Cancel(STARTUP_CAL_REASON_CANCELLED);
    EmitterPwm_Disable();
    App_SetStage(APP_START_RAW);
    return BOARD_OK;
}
static void App_HpFailure(uint32_t reason)
{
    if (s_app_private.hp_failure == 0U)
        s_app_private.hp_failure = reason;
}
board_result_t App_CalibrationSave(uint32_t job_id)
{
    if(s_app_private.hp_active||s_app_private.store_pending||!PulseOut_IsIdle()||!ShotReport_IsIdle()||
       s_app_private.diag_owner!=APP_DIAG_NONE||s_app.measurement_ready!=0U||
       GateMarker_IsActive())return BOARD_BUSY;
    if(job_id==0U||job_id!=s_hpcal.job_id)return BOARD_EXPIRED;
    if(!s_app_private.startup_complete ||
       (s_app.startup_stage!=APP_START_READY&&s_app.startup_stage!=APP_START_RAW))return BOARD_NOT_READY;
    if(!s_hpcal.valid||!s_cal.valid||s_cal.phase!=STARTUP_CAL_LIGHT||!AdcStream_IsRunning()||
       !PowerMonitor_IsQualified()||!EmitterPwm_IsEnabled()||s_emitter.high_us!=s_emitter.period_us)
        return BOARD_NOT_READY;
    if(s_hpcal.loaded_from_flash&&s_app.stored_record_valid){
        GateApp_LeaveMeasurement(true);
        return CalStore_ConfirmLoaded()?BOARD_OK:BOARD_ERROR;
    }
    GateApp_LeaveMeasurement(true);
    if(!App_BuildPackage(true,false))return BOARD_INVALID;
    App_Invalidate();
    s_app_private.store_pending=true;s_app_private.store_stop_requested=false;
    s_app_private.store_comm_abort=false;
    s_app_private.store_started_ms=HAL_GetTick();s_app.calibration_active=1U;
    s_app.stored_record_applied=0U;
    App_SetStage(APP_START_STORE_STOP);
    return BOARD_OK;
}
static void App_StoreService(void)
{
    if(!s_app_private.store_pending)return;
    if(s_app.startup_stage==APP_START_STORE_STOP) {
        uint32_t elapsed=HAL_GetTick()-s_app_private.store_started_ms;
        if(!s_app_private.store_stop_requested) {
            if(AdcStream_Stop()!=BOARD_OK)return;
            s_app_private.store_stop_requested=true;
        }
        if(!AdcStream_IsQuiescent()) {
            if(elapsed>100U) {
                App_Failure(APP_FAULT_STORE,1U);App_SetStage(APP_START_FAULT);
            }
            return;
        }
        if(!PulseOut_IsIdle()||EmitterPwm_IsEnabled()||
           (Board_CheckConfiguration()&BOARD_CONFIG_ACQUISITION)!=0U) {
            App_Failure(APP_FAULT_STORE,2U);App_SetStage(APP_START_FAULT);return;
        }
        /* 总截止覆盖ADC停转、应用队列清空、CAN软件队列和硬件邮箱中止；不写Flash期间漏清。 */
        if(!s_app_private.store_comm_abort) {
            ShotReport_AbortPending();
            CanRaw_MaintenanceAbort();
            s_app_private.store_comm_abort=true;
        }
        bool can_drained=!CanRaw_IsReady()||CanRaw_TxIdle();
        if(!ShotReport_IsIdle()||!can_drained) {
            if(elapsed>100U) {
                App_Failure(APP_FAULT_STORE,4U);App_SetStage(APP_START_FAULT);
            }
            return;
        }
        CanRaw_MaintenanceBoundary();
        if(!CalStore_Request(&s_app_private.stored.package,sizeof(s_app_private.stored.package))) {
            App_Failure(APP_FAULT_STORE,3U);App_SetStage(APP_START_FAULT);return;
        }
        App_SetStage(APP_START_STORE_WRITE);
    } else {
        CalStore_Service(PowerMonitor_IsQualified()&&AdcStream_IsQuiescent()&&!EmitterPwm_IsEnabled());
        if(s_store.state!=CAL_STORE_DONE&&s_store.state!=CAL_STORE_FAILED)return;
        if(s_store.state==CAL_STORE_FAILED)App_Failure(APP_FAULT_STORE,s_store.reason);
        else s_app_private.failure_faults&=~APP_FAULT_STORE;
        App_ReloadStored();
        s_app_private.store_pending=false;s_app.calibration_active=0U;
        CanRaw_MaintenanceBoundary();
        /* SAVE即显式空管维护：重走供电/正式校准、暗/有光检查和新段自检，不直接回READY。 */
        App_NewTask(STARTUP_CAL_SOURCE_CONFIRMED);
        s_app_private.boot_started=s_app_private.boot_complete=false;s_app.boot_status=0U;
        s_app_private.frontend_started=false;s_app_private.stream_requested=false;
        App_ResetSupply();App_SetStage(APP_START_SUPPLY);
    }
}
static board_result_t App_CalControl(uint8_t opcode,uint32_t argument,uint32_t *value)
{
    if(opcode>=CAL_CONTROL_MARKER_CAPABILITY&&opcode<=CAL_CONTROL_MARKER_BIND) {
        gate_marker_env_t env;
        App_MarkerEnv(&env);
        return GateMarker_Control(opcode,argument,value,&env);
    }
    if(opcode==CAL_CONTROL_START)return App_HighpassRequest(argument==1U,2U,value);
    if(opcode==CAL_CONTROL_CANCEL){board_result_t r=App_HighpassCancel(argument);*value=argument;return r;}
    if(opcode==CAL_CONTROL_SAVE){board_result_t r=App_CalibrationSave(argument);*value=argument;return r;}
    if(opcode==CAL_CONTROL_SET_MODE){board_result_t r=GateApp_RequestMode(argument,App_GateQualified());*value=argument;return r;}
    if(opcode==CAL_CONTROL_SET_EPOCH){board_result_t r=App_GateEpochSet(argument);*value=argument;return r;}
    if(opcode==CAL_CONTROL_GATE_READ)return GateApp_ReadField(argument,value);
    if(opcode!=CAL_CONTROL_READ)return BOARD_INVALID;
    switch(argument) {
    case 0U:*value=s_hpcal.job_id;break;case 1U:*value=s_app.startup_stage;break;
    case 2U:*value=s_hpcal.status;break;case 3U:*value=s_hpcal.reason;break;
    case 4U:*value=s_app.calibration_active|(s_hpcal.valid<<1U)|((s_hpcal.fitted_mask&3U)<<2U)|
                   (s_app.light_cal_valid<<4U);break;
    case 5U:*value=s_app.calibration_job_ms;break;case 6U:*value=s_adc.segment;break;
    case 0x300U:*value=s_store.state;break;case 0x301U:*value=s_store.reason;break;
    case 0x302U:*value=s_store.active_slot;break;case 0x303U:*value=s_store.sequence;break;
    case 0x304U:*value=s_store.slot_a;break;case 0x305U:*value=s_store.slot_b;break;
    case 0x306U:*value=s_app.stored_record_valid|(s_app.stored_record_applied<<1U);break;
    default: {
        const volatile hpcal_result_t *r;
        uint32_t field;
        if(argument>=0x100U&&argument<=0x108U){r=&s_hpcal.forward;field=argument-0x100U;}
        else if(argument>=0x200U&&argument<=0x208U){r=&s_hpcal.reverse;field=argument-0x200U;}
        else return BOARD_INVALID;
        switch(field){case 0U:*value=r->job_id;break;case 1U:*value=r->reason;break;case 2U:*value=r->tau_us;break;
            case 3U:*value=r->r2_ppm;break;case 4U:*value=r->fit_rms_q8;break;
            case 5U:*value=(uint32_t)r->amplitude_q16;break;case 6U:*value=r->noise_q8;break;
            case 7U:*value=r->tau_early_us;break;default:*value=r->tau_late_us;break;}
        break;
    }}
    return BOARD_OK;
}
static bool App_HpRequestStatic(startup_cal_phase_t phase, app_startup_stage_t stage)
{
    s_app.calibration_phase = (uint32_t)phase;
    startup_cal_context_t c = App_CalContext();
    if (!StartupCal_Request(&s_app_private.config, &c, true, HAL_GetTick()))
        return false;
    App_SetStage(stage);
    return true;
}
static void App_HpRestoreLight(void)
{
    if (!EmitterPwm_IsEnabled() &&
        (EmitterPwm_Configure(BOARD_EMITTER_CONTINUOUS_PERIOD_US, BOARD_EMITTER_CONTINUOUS_PERIOD_US) != BOARD_OK ||
         EmitterPwm_Enable() != BOARD_OK)) {
        App_Failure(APP_FAULT_EMITTER, BOARD_ERROR);
        App_SetStage(APP_START_FAULT);
        return;
    }
    if (!App_HpRequestStatic(STARTUP_CAL_LIGHT, APP_START_HP_LIGHT_SETTLE)) {
        App_Failure(APP_FAULT_HIGHPASS, HPCAL_REASON_BASELINE);
        App_InvalidateCalibration();
        EmitterPwm_Disable();
        App_SetStage(APP_START_RAW);
    }
}
static void App_HpService(void)
{
    uint32_t now = HAL_GetTick();
    app_startup_stage_t stage = (app_startup_stage_t)s_app.startup_stage;
    bool dynamic = stage == APP_START_HP_OFF || stage == APP_START_HP_ON;
    bool on = stage == APP_START_HP_ON || stage == APP_START_HP_LIGHT_SETTLE || stage == APP_START_HP_PRECHECK;
    if (!s_app_private.hp_active)
        return;
    s_app.calibration_job_ms = now - s_app_private.hp_started_ms;
    if (!PowerMonitor_IsQualified() || !AdcStream_IsRunning() ||
        App_StreamErrors() != s_app_private.hp_stream_errors) {
        App_Failure(APP_FAULT_HIGHPASS, HPCAL_REASON_CONDITION);
        App_InvalidateCalibration();
        EmitterPwm_Disable();
        App_SetStage(APP_START_RAW);
        return;
    }
    if (!dynamic || s_app_private.hp_edge_started) {
        if (EmitterPwm_IsEnabled() != on ||
            (on && s_emitter.high_us != s_emitter.period_us)) {
            App_Failure(APP_FAULT_EMITTER, BOARD_NOT_READY);
            App_SetStage(APP_START_FAULT);
            return;
        }
    } else if (EmitterPwm_IsEnabled() == on) {
        App_Failure(APP_FAULT_EMITTER, BOARD_NOT_READY);
        App_SetStage(APP_START_FAULT);
        return;
    }
    if (dynamic) {
        if (!s_app_private.hp_edge_started) {
            adc_stream_snapshot_t snapshot;
            if (AdcStream_GetSnapshot(&snapshot) != BOARD_OK) {
                if (now - s_app_private.stage_ms >= 1000U) {
                    App_Failure(APP_FAULT_HIGHPASS, HPCAL_REASON_EDGE);
                    App_InvalidateCalibration();
                    EmitterPwm_Disable();
                    App_SetStage(APP_START_RAW);
                }
                return;
            }
            uint64_t before = snapshot.trigger_ticks - snapshot.run_start_ticks, ticks;
            if (on) {
                if (EmitterPwm_Configure(BOARD_EMITTER_CONTINUOUS_PERIOD_US, BOARD_EMITTER_CONTINUOUS_PERIOD_US) != BOARD_OK ||
                    EmitterPwm_Enable() != BOARD_OK) {
                    App_Failure(APP_FAULT_EMITTER, BOARD_ERROR); App_SetStage(APP_START_FAULT); return;
                }
            } else EmitterPwm_Disable();
            board_result_t captured = SampleClock_Capture(&ticks, NULL, NULL);
            uint64_t after = captured == BOARD_OK ? ticks - snapshot.run_start_ticks : before + BOARD_SAMPLE_HZ;
            s_app.calibration_phase = on ? STARTUP_CAL_LIGHT : STARTUP_CAL_DARK;
            if (!HpCal_StartDirection(on ? HPCAL_LIGHT_ON : HPCAL_LIGHT_OFF, before, after,
                                     &s_app_private.hp_precondition, now) && s_hpcal.status != HPCAL_FAILED)
                HpCal_Fail(HPCAL_REASON_INVALID);
            s_app_private.hp_edge_started = true;
        }
        startup_cal_context_t c = App_CalContext();
        HpCal_Service(now, &c, true);
        if (s_hpcal.status == HPCAL_COMPLETE || s_hpcal.status == HPCAL_FAILED ||
            s_hpcal.status == HPCAL_CANCELLED) {
            if (s_hpcal.status != HPCAL_COMPLETE) App_HpFailure(s_hpcal.reason);
            if (on) App_HpRestoreLight();
            else if (!App_HpRequestStatic(STARTUP_CAL_DARK, APP_START_HP_DARK_SETTLE)) {
                App_HpFailure(HPCAL_REASON_BASELINE);
                App_HpRestoreLight();
            }
        }
        return;
    }
    startup_cal_context_t c = App_CalContext();
    StartupCal_Service(now, &c, PowerMonitor_IsQualified() && AdcStream_FrontendReady());
    if (StartupCal_GetStatus() == STARTUP_CAL_VALID) {
        if (stage == APP_START_HP_PRECHECK) {
            (void)StartupCal_GetResultForPhase(STARTUP_CAL_LIGHT, &s_app_private.hp_precondition);
            StartupCal_Cancel(STARTUP_CAL_REASON_CONDITION);
            s_app_private.hp_edge_started = false;
            App_SetStage(APP_START_HP_OFF);
        } else if (!on) {
            (void)StartupCal_GetResultForPhase(STARTUP_CAL_DARK, &s_app_private.hp_precondition);
            StartupCal_Cancel(STARTUP_CAL_REASON_CONDITION);
            s_app_private.hp_edge_started = false;
            App_SetStage(APP_START_HP_ON);
        } else {
            s_app_private.hp_active = false;
            s_app.calibration_active = 0U;
            s_app_private.light_output_started = true;
            if (!HpCal_Commit(&c, s_app_private.hp_failure == 0U))
                App_Failure(APP_FAULT_HIGHPASS, s_app_private.hp_failure != 0U
                                                  ? s_app_private.hp_failure : HPCAL_REASON_CONDITION);
            App_SetStage((app_startup_stage_t)s_app_private.hp_return_stage);
            if (!s_app_private.startup_complete) {
                s_app.startup_elapsed_ms = now - s_app_private.started_ms;
                s_app_private.startup_complete = true;
            }
        }
    } else if (StartupCal_GetStatus() == STARTUP_CAL_FAILED || StartupCal_GetStatus() == STARTUP_CAL_CANCELLED) {
        App_HpFailure(HPCAL_REASON_BASELINE);
        if (!on) App_HpRestoreLight();
        else {
            App_Failure(APP_FAULT_HIGHPASS, HPCAL_REASON_BASELINE);
            App_InvalidateCalibration();
            EmitterPwm_Disable();
            App_SetStage(APP_START_RAW);
        }
    }
}
static void App_StartupService(void)
{
    uint32_t now = HAL_GetTick();
    App_TimeoutService(now);
    if ((s_app.config_faults & BOARD_CONFIG_ADC_CORE) != 0U) {
        App_SetStage(APP_START_FAULT);
        return;
    }
    if (!PowerMonitor_CanUseAdc()) {
        if (s_app.startup_stage != APP_START_POWER_WAIT) {
            App_Invalidate();
            s_app_private.frontend_started = false;
            s_app_private.stream_requested = false;
            s_app_private.diag_done = false;
            s_app_private.diag_owner = APP_DIAG_NONE;
        }
        App_SetStage(APP_START_POWER_WAIT);
        return;
    }
    if ((s_app_private.auto_cal || s_app.startup_stage == APP_START_READY) &&
        s_app.calibration_phase == STARTUP_CAL_LIGHT &&
        s_app_private.light_output_started && !EmitterPwm_IsEnabled() &&
        AdcStream_State() != ADC_STREAM_FAULT) {
        StartupCal_Fail(STARTUP_CAL_REASON_CONDITION);
        App_Failure(APP_FAULT_EMITTER, BOARD_NOT_READY);
        s_app_private.auto_cal = false;
        EmitterPwm_Disable();
        App_SetStage(APP_START_FAULT);
        return;
    }
    switch ((app_startup_stage_t)s_app.startup_stage) {
    case APP_START_HP_OFF:
    case APP_START_HP_DARK_SETTLE:
    case APP_START_HP_ON:
    case APP_START_HP_LIGHT_SETTLE:
    case APP_START_HP_PRECHECK:
        App_HpService();
        break;
    case APP_START_STORE_STOP:
    case APP_START_STORE_WRITE:
        App_StoreService();
        break;
    case APP_START_POWER_WAIT:
        if (AdcStream_State() == ADC_STREAM_FAULT) {
            if (AdcStream_Recover() == BOARD_OK) {
                App_SetStage(APP_START_ADC);
            }
        } else if (AdcStream_Init() == BOARD_OK) {
            App_SetStage(APP_START_ADC);
        }
        break;
    case APP_START_ADC:
        if (AdcStream_State() == ADC_STREAM_FAULT) {
            App_Failure(APP_FAULT_ADC_START, BOARD_ERROR);
            App_SetStage(APP_START_FAULT);
        } else if (AdcStream_IsCoreReady() && (AdcStream_State() == ADC_STREAM_STOPPED)) {
            App_ResetSupply();
            App_SetStage(APP_START_SUPPLY);
        }
        break;
    case APP_START_SUPPLY:
        App_SupplyService(false);
        break;
    case APP_START_FORMAL_CAL:
        if (!s_app_private.formal_requested) {
            if (AdcStream_RequestCalibration() == BOARD_OK)
                s_app_private.formal_requested = true;
        } else if (AdcStream_IsCoreReady() && (AdcStream_State() == ADC_STREAM_STOPPED)) {
            s_app_private.next_diag_ms = now;
            App_SetStage(APP_START_SUPPLY_VERIFY);
        }
        break;
    case APP_START_SUPPLY_VERIFY:
        App_SupplyService(true);
        break;
    case APP_START_FRONTEND:
        if (!s_app_private.task_started) {
            s_app_private.task_started = true;
            s_app_private.task_started_ms = now;
        }
        if (!s_app_private.frontend_started) {
            s_app_private.frontend_started = true;
            s_app_private.frontend_started_ms = now;
        }
        if (AdcStream_Prepare() != BOARD_OK) {
            App_Failure(APP_FAULT_ADC_START, BOARD_ERROR);
            App_SetStage(APP_START_FAULT);
            break;
        }
        if ((AnalogOut_Init() != BOARD_OK) || !AnalogOut_ThresholdSettled()) {
            if ((now - s_app_private.frontend_started_ms) < BOARD_ADC_TIMEOUT_MS)
                break;
            /* DAC失败只保留原始采样排查资格，不能继续自动点亮或提交标定。 */
            App_Failure(APP_FAULT_ANALOG, BOARD_NOT_READY);
            App_InvalidateCalibration();
            s_app_private.skip_analog = true;
        } else {
            s_app_private.failure_faults &= ~APP_FAULT_ANALOG;
        }
        if (AdcStream_FrontendReady()) {
            s_app_private.next_diag_ms = now;
            s_app_private.clock_requested = false;
            App_SetStage(s_app_private.skip_analog ? APP_START_CLOCK : APP_START_ANALOG);
        }
        break;
    case APP_START_ANALOG:
    case APP_START_LIGHT_ANALOG:
        if (s_app_private.skip_analog) {
            if (s_app_private.diag_done) {
                s_app_private.diag_owner = APP_DIAG_NONE;
                s_app_private.diag_done = false;
            }
            if (s_app_private.diag_owner == APP_DIAG_NONE) {
                s_app_private.clock_requested = false;
                App_SetStage(APP_START_CLOCK);
            }
        } else
            App_AnalogService();
        break;
    case APP_START_CLOCK:
        if ((s_app.config_faults & (BOARD_CONFIG_TIM2 | BOARD_CONFIG_CASCADE)) != 0U) {
            App_SetStage(APP_START_FAULT);
            break;
        }
        if (!s_app_private.clock_requested) {
            if (SampleClock_ProbeRequest() == BOARD_OK)
                s_app_private.clock_requested = true;
        } else if (SampleClock_ProbePoll() == BOARD_OK) {
            s_app_private.stream_requested = false;
            App_SetStage(APP_START_STREAM);
        }
        break;
    case APP_START_STREAM:
        if (!App_LocalConfigured()) {
            App_SetStage(APP_START_FAULT);
            break;
        }
        if (!s_app_private.stream_requested) {
            board_result_t result = (s_app_private.auto_cal && s_app.calibration_phase == STARTUP_CAL_LIGHT)
                                        ? AdcStream_StartIlluminated() : AdcStream_Start();
            if (result == BOARD_OK)
                s_app_private.stream_requested = true;
            else if (result != BOARD_BUSY) {
                App_Failure(APP_FAULT_ADC_START, (uint32_t)result);
                App_SetStage(APP_START_FAULT);
            }
        } else if (AdcStream_IsRunning()) {
            s_app_private.boot_started = false;
            s_app_private.boot_complete = false;
            s_app.boot_status = 0U;
            App_SetStage(APP_START_SELFTEST);
        }
        break;
    case APP_START_SELFTEST:
        if (!AdcStream_IsRunning())
            break;
        if (!s_app_private.boot_started) {
            s_app_private.boot_started = true;
            s_app_private.boot_ms = now;
            s_app_private.boot_samples = s_adc.samples;
            s_app_private.boot_errors = App_StreamErrors();
            s_app_private.boot_segment = s_adc.segment;
        } else if ((now - s_app_private.boot_ms) >= BOARD_BOOT_SAMPLE_MS) {
            uint64_t expected = (uint64_t)(now - s_app_private.boot_ms) * BOARD_SAMPLE_PER_MS;
            s_app.boot_samples = s_adc.samples - s_app_private.boot_samples;
            s_app.boot_status =
                ((s_app.boot_samples >= expected * BOARD_RATE_MIN_PERCENT / BOARD_RATE_PERCENT_BASE) &&
                 (s_app.boot_samples <= expected * BOARD_RATE_MAX_PERCENT / BOARD_RATE_PERCENT_BASE) &&
                 (s_app_private.boot_errors == App_StreamErrors()) &&
                 (s_app_private.boot_segment == s_adc.segment))
                    ? 1U
                    : 2U;
            s_app_private.boot_complete = true;
            if (s_app.boot_status == 2U) {
                App_Failure(APP_FAULT_BOOT_RATE, BOARD_ERROR);
                (void)AdcStream_Stop();
                App_SetStage(APP_START_FAULT);
            } else if (s_app_private.auto_cal && (s_app.analog_ready != 0U)) {
                startup_cal_context_t c = App_CalContext();
                if (StartupCal_Request(&s_app_private.config, &c, true, s_app_private.task_started_ms))
                    App_SetStage(s_app.calibration_phase == STARTUP_CAL_LIGHT ? APP_START_LIGHT_CAL
                                                                            : APP_START_DARK_CAL);
                else {
                    App_Failure(APP_FAULT_TASK_TIMEOUT, STARTUP_CAL_REASON_INVALID);
                    App_SetStage(APP_START_RAW);
                }
            } else
                App_SetStage(APP_START_RAW);
        }
        break;
    case APP_START_DARK_CAL:
    case APP_START_LIGHT_CAL:
    case APP_START_READY: {
        startup_cal_context_t c = App_CalContext();
        bool conditions = PowerMonitor_IsQualified() && AdcStream_IsRunning() && (s_app.analog_ready != 0U) &&
                          (s_app.calibration_phase == STARTUP_CAL_LIGHT
                               ? (EmitterPwm_IsEnabled() && s_emitter.high_us == s_emitter.period_us)
                               : (s_emitter.enabled == 0U));
        StartupCal_Service(now, &c, conditions);
        if (StartupCal_GetStatus() == STARTUP_CAL_VALID) {
            if (s_app.calibration_phase == STARTUP_CAL_DARK) {
                s_app.dark_cal_done = 1U;
                App_SetStage(APP_START_DARK_READY);
            } else {
                s_app_private.auto_cal = false;
                bool initial_light=s_app.startup_stage==APP_START_LIGHT_CAL;
                App_SetStage(APP_START_READY);
                if(initial_light&&s_app.stored_record_valid&&CalRecord_Matches(&s_app_private.stored.package.optical,&c)) {
                    HpCal_UseStored(&s_app_private.stored.package.optical.forward,&s_app_private.stored.package.optical.reverse,&c);
                    s_app.stored_record_applied=1U;
                }
                HpCal_Service(now, &c, conditions);
            }
            if (s_app.calibration_phase == STARTUP_CAL_LIGHT && !s_app_private.startup_complete) {
                s_app.startup_elapsed_ms = now - s_app_private.started_ms;
                s_app_private.startup_complete = true;
            }
        } else if ((StartupCal_GetStatus() == STARTUP_CAL_FAILED) ||
                   (StartupCal_GetStatus() == STARTUP_CAL_CANCELLED)) {
            HpCal_Cancel(HPCAL_REASON_CONDITION);
            s_app_private.auto_cal = false;
            if (s_app.calibration_phase == STARTUP_CAL_LIGHT)
                EmitterPwm_Disable();
            if (StartupCal_GetStatus() == STARTUP_CAL_FAILED)
                App_Failure(APP_FAULT_TASK_TIMEOUT, s_cal.reason);
            App_SetStage(APP_START_RAW);
        }
        break;
    }
    case APP_START_DARK_READY:
        /* 暗场结果已独立保存。明确切段后开启光源，不能混入点亮过渡样本。 */
        if (AdcStream_Stop() == BOARD_OK) {
            StartupCal_Cancel(STARTUP_CAL_REASON_CONDITION);
            s_app.calibration_phase = STARTUP_CAL_LIGHT;
            s_app.analog_ready = s_app.dark_cal_valid = 0U;
            s_app_private.reference_count = 0U;
            s_app_private.task_started_ms = now;
            s_app_private.task_expired = false;
            s_app_private.light_output_started = false;
            s_app_private.boot_started = s_app_private.boot_complete = false;
            s_app.boot_status = 0U;
            App_SetStage(APP_START_LIGHT_PREPARE);
        }
        break;
    case APP_START_LIGHT_PREPARE:
        if (AdcStream_State() != ADC_STREAM_STOPPED)
            break;
        if (!s_app_private.auto_cal) {
            s_app_private.skip_analog = true;
            s_app_private.clock_requested = false;
            App_SetStage(APP_START_ANALOG);
            break;
        }
        if ((s_app.config_faults & BOARD_CONFIG_PWM) != 0U ||
            EmitterPwm_Configure(BOARD_EMITTER_CONTINUOUS_PERIOD_US, BOARD_EMITTER_CONTINUOUS_PERIOD_US) != BOARD_OK ||
            EmitterPwm_Enable() != BOARD_OK) {
            App_Failure(APP_FAULT_EMITTER, BOARD_NOT_READY);
            App_SetStage(APP_START_FAULT);
            break;
        }
        s_app_private.light_output_started = true;
        s_app_private.next_diag_ms = now;
        s_app_private.clock_requested = false;
        App_SetStage(APP_START_LIGHT_ANALOG);
        break;
    default:
        break;
    }
    if (AdcStream_State() == ADC_STREAM_FAULT) {
        App_Invalidate();
        s_app_private.stream_requested = false;
        App_SetStage(APP_START_FAULT);
    }
}

static void App_DebugCommand(void)
{
    uint32_t command = s_app.command, arg0 = s_app.arg0, arg1 = s_app.arg1;
    board_result_t result = BOARD_INVALID;
    uint64_t ticks;
    if (command == 0U)
        return;
    s_app.command = 0U;
    if(s_app_private.store_pending&&command!=APP_CMD_CANCEL_CAL) {
        s_app.command_result=BOARD_BUSY;return;
    }
    switch (command) {
    case APP_CMD_RECOVER:
        result = AdcStream_State() == ADC_STREAM_STOPPED ? AdcStream_RequestCalibration() : AdcStream_Recover();
        if (result == BOARD_OK) {
            App_Invalidate();
            s_app_private.skip_analog = false;
            s_app_private.frontend_started = false;
            s_app_private.failure_faults &= ~(APP_FAULT_ADC_START | APP_FAULT_BOOT_RATE);
            s_app_private.diag_owner = APP_DIAG_NONE;
            s_app_private.diag_done = false;
            App_SetStage(APP_START_ADC);
        }
        break;
    case APP_CMD_DIAGNOSTIC:
        if (s_app_private.diag_owner != APP_DIAG_NONE || GateMarker_IsActive())
            result = BOARD_BUSY;
        else {
            bool running = AdcStream_IsRunning();
            result = AdcStream_DiagnosticRequest(arg0);
            if (result == BOARD_OK) {
                App_Invalidate();
                s_app_private.diag_owner = APP_DIAG_USER;
                s_app_private.user_diagnostic_running = running;
                s_app_private.recheck_after_maintenance = false;
                App_SetStage(APP_START_RAW);
            }
        }
        break;
    case APP_CMD_DAC:
        result = arg0 <= BOARD_DAC_MAX_CODE ? AnalogOut_SetThreshold((uint16_t)arg0) : BOARD_INVALID;
        break;
    case APP_CMD_EMITTER_CONFIG:
        result = ((s_app.config_faults & BOARD_CONFIG_PWM) == 0U) ? EmitterPwm_Configure(arg0, arg1)
                                                                  : BOARD_NOT_READY;
        if (result == BOARD_OK && (s_emitter.enabled != 0U || s_app_private.hp_active)) {
            App_InvalidateCalibration();
            s_app_private.skip_analog = true;
            if (s_app_private.diag_owner == APP_DIAG_ANALOG)
                (void)AdcStream_CancelDiagnostic();
            if (AdcStream_IsRunning())
                App_SetStage(APP_START_RAW);
        }
        break;
    case APP_CMD_EMITTER_ENABLE:
        if (!PowerMonitor_IsQualified() || !AdcStream_FrontendReady() ||
            ((s_app.config_faults & BOARD_CONFIG_PWM) != 0U))
            result = BOARD_NOT_READY;
        else {
            App_InvalidateCalibration();
            s_app_private.skip_analog = true;
            if (s_app_private.diag_owner == APP_DIAG_ANALOG)
                (void)AdcStream_CancelDiagnostic();
            result = EmitterPwm_Enable();
            if (AdcStream_IsRunning())
                App_SetStage(APP_START_RAW);
        }
        break;
    case APP_CMD_EMITTER_DISABLE:
        if (s_app.calibration_phase == STARTUP_CAL_LIGHT || s_app_private.hp_active) {
            App_InvalidateCalibration();
            if (s_app_private.diag_owner == APP_DIAG_ANALOG)
                (void)AdcStream_CancelDiagnostic();
            s_app_private.skip_analog = true;
            if (AdcStream_IsRunning())
                App_SetStage(APP_START_RAW);
        }
        EmitterPwm_Disable();
        result = BOARD_OK;
        break;
    case APP_CMD_PULSE:
        if (s_app_private.hp_active) { result = BOARD_BUSY; break; }
        if (PowerMonitor_IsQualified() && AdcStream_IsRunning() && (s_app.boot_status == 1U) &&
            ((s_app.config_faults & BOARD_CONFIG_PULSE_DMA) == 0U) && (arg0 < BOARD_PULSE_CHANNELS) &&
            (SampleClock_Capture(&ticks, NULL, NULL) == BOARD_OK))
            result = PulseOut_Schedule((pulse_channel_t)arg0, ticks + arg1);
        else
            result = BOARD_NOT_READY;
        break;
    case APP_CMD_COMPARATOR:
        result = ((arg0 == 0U) || (PowerMonitor_IsQualified() && AdcStream_FrontendReady()))
                     ? AnalogOut_EnableComparator(arg0 != 0U)
                     : BOARD_NOT_READY;
        break;
    case APP_CMD_STOP:
        GateApp_LeaveMeasurement(true);
        result = AdcStream_Stop();
        if (result == BOARD_OK) {
            App_Invalidate();
            App_SetStage(APP_START_STOPPED);
        }
        break;
    case APP_CMD_START:
        if (AdcStream_IsCoreReady() && AdcStream_FrontendReady() &&
            (AdcStream_State() == ADC_STREAM_STOPPED)) {
            App_Invalidate();
            s_app_private.skip_analog = true;
            s_app_private.clock_requested = false;
            App_SetStage(APP_START_CLOCK);
            result = BOARD_OK;
        } else
            result = BOARD_NOT_READY;
        break;
    case APP_CMD_LED_TEST:
        BoardLed_ConfirmEvent();
        result = BOARD_OK;
        break;
    case APP_CMD_CAN_TEST:
        if (arg0 <= BOARD_CAN_STD_ID_MAX) {
            can_raw_frame_t frame = {.id = (uint16_t)arg0, .dlc = BOARD_CAN_DEBUG_DLC};
            uint32_t i;
            for (i = 0U; i < BOARD_CAN_DEBUG_DLC; ++i)
                frame.data[i] = (uint8_t)(arg1 >> (i * 8U));
            result = CanRaw_Send(&frame);
        }
        break;
    case APP_CMD_APPLY_CONFIG: {
        startup_config_t requested = s_startup_config;
        if (!s_app_private.startup_complete || s_app_private.store_pending || s_app_private.hp_active ||
            GateMarker_IsActive() ||
            (s_app.startup_stage!=APP_START_READY&&s_app.startup_stage!=APP_START_RAW&&s_app.startup_stage!=APP_START_STOPPED))
            result = BOARD_BUSY;
        else if (arg0 != 1U)
            result = BOARD_INVALID;
        else if ((s_emitter.enabled != 0U) || !PowerMonitor_IsQualified() || !AdcStream_IsCoreReady())
            result = BOARD_NOT_READY;
        else if (s_app_private.diag_owner != APP_DIAG_NONE)
            result = BOARD_BUSY;
        else if (!StartupConfig_Validate(&requested))
            result = BOARD_INVALID;
        else {
            if (result == BOARD_OK) GateApp_LeaveMeasurement(true);
            result = AdcStream_IsRunning()
                         ? AdcStream_Stop()
                         : ((AdcStream_State() == ADC_STREAM_STOPPED) ? BOARD_OK : BOARD_BUSY);
            if (result == BOARD_OK) {
                s_app_private.config = requested;
                ++s_app.config_generation;
                App_Invalidate();
                App_NewTask(STARTUP_CAL_SOURCE_CONFIRMED);
                App_ResetSupply();
                s_app_private.restart_after_stop = true;
                App_SetStage(APP_START_STOPPED);
            }
        }
        break;
    }
    case APP_CMD_CANCEL_CAL:
        if(s_app_private.store_pending) {
            CalStore_Cancel();s_app_private.store_pending=false;s_app.calibration_active=0U;
            App_ReloadStored();
            EmitterPwm_Disable();App_SetStage(APP_START_STOPPED);result=BOARD_OK;break;
        }
        if (s_app_private.hp_active) EmitterPwm_Disable();
        HpCal_Cancel(HPCAL_REASON_CANCELLED);
        s_app_private.hp_active = false;
        s_app.calibration_active = 0U;
        StartupCal_Cancel(STARTUP_CAL_REASON_CANCELLED);
        s_app_private.auto_cal = false;
        s_app_private.skip_analog = true;
        if (s_app.calibration_phase == STARTUP_CAL_LIGHT)
            EmitterPwm_Disable();
        if (s_app_private.diag_owner == APP_DIAG_ANALOG)
            (void)AdcStream_CancelDiagnostic();
        if (AdcStream_IsRunning())
            App_SetStage(APP_START_RAW);
        result = BOARD_OK;
        break;
    case APP_CMD_HIGHPASS_CAL: {
        uint32_t job;
        result = App_HighpassRequest(arg0 == 1U, 1U, &job);
        break;
    }
    case APP_CMD_SAVE_CAL:
        result=arg0==1U?App_CalibrationSave(s_hpcal.job_id):BOARD_INVALID;
        break;
    case APP_CMD_GATE_MODE:
        result=GateApp_RequestMode(arg0,App_GateQualified());
        break;
    case APP_CMD_GATE_APPLY_PROFILE:
        if(arg0==0U)result=BOARD_INVALID;
        else if(!s_app_private.startup_complete||
                (s_app.startup_stage!=APP_START_READY&&s_app.startup_stage!=APP_START_RAW&&
                 s_app.startup_stage!=APP_START_STOPPED))
            result=BOARD_NOT_READY;
        else if(s_app_private.store_pending||s_app_private.hp_active||
                s_app_private.diag_owner!=APP_DIAG_NONE||!PulseOut_IsIdle()||!ShotReport_IsIdle())
            result=BOARD_BUSY;
        else {
            result=GateApp_ApplyStaging(arg0);
            GateApp_UpdateCalMetrics();
        }
        break;
    case APP_CMD_GATE_SAVE_PROFILE:
        result=arg0==1U?App_GateProfileSave():BOARD_INVALID;
        break;
    case APP_CMD_GATE_EPOCH:
        result=App_GateEpochSet(arg0);
        break;
    default:
        break;
    }
    s_app.command_result = (uint32_t)result;
}

void App_Init(void)
{
    startup_config_t defaults;
    /* 上下文与消费者在应用运行中断启用之前就绪。TIM7的HAL计时不能停止。 */
    s_app.reset_csr = s_board.early_valid ? s_board.reset_csr : RCC->CSR;
    __HAL_RCC_CLEAR_RESET_FLAGS();
    StartupConfig_Defaults(&defaults);
    s_startup_config = defaults;
    (void)App_ReadConfig();
    StartupCal_Init();
    HpCal_Init();
    GateProfileStore_Init();
    GateMarker_Init();
    GateApp_Init();
    CalStore_Init();
    App_ReloadStored();
    CalControl_Init(App_CalControl);
    ShotReport_SetEpochRequester(App_ProbeEpoch);
    AdcStream_SetStatsObserver(App_Stats, NULL);
    AdcStream_SetSamplesObserver(App_Samples, NULL);
    s_app_private.started_ms = s_app_private.stage_ms = HAL_GetTick();
    BoardLed_Init();
    EmitterPwm_Init();
    s_app.config_faults = Board_CheckConfiguration();
    if ((s_app.config_faults & BOARD_CONFIG_PULSE_DMA) == 0U)
        PulseOut_Init();
    else
        Board_PulsePinsLow();
    (void)AnalogOut_EnableComparator(false);
    PowerMonitor_Init();
    Board_InitRuntime();
    if (((s_board.failed_mask & (1UL << BOARD_BOOT_CAN)) == 0U) &&
        ((s_app.config_faults & BOARD_CONFIG_CAN) == 0U))
        (void)CanRaw_Init();
    App_NewTask(STARTUP_CAL_SOURCE_BOOT);
    s_app_private.last_loop_cycles = DWT->CYCCNT;
    s_app_private.initialized = true;
    Board_BootMark(BOARD_BOOT_APP);
}

void App_Loop(void)
{
    uint32_t now = HAL_GetTick();
    uint32_t elapsed = (DWT->CYCCNT - s_app_private.last_loop_cycles) / BOARD_CYCLES_PER_US;
    can_raw_frame_t frame;
    s_app_private.last_loop_cycles = DWT->CYCCNT;
    if (elapsed > s_app.loop_max_us)
        s_app.loop_max_us = elapsed;
    PowerMonitor_Service();
    AdcStream_Service();
    if ((s_app.config_faults & BOARD_CONFIG_PULSE_DMA) == 0U)
        PulseOut_Service();
    App_PollDiagnostic();
    CanRaw_Service();
    ShotReport_SetContext(s_adc.segment, s_app.config_generation);
    ShotReport_Service();
    if (CanRaw_Receive(&frame) == BOARD_OK) {
        s_app.last_rx_id = frame.id;
        if(!CalControl_OnCan(&frame))(void)ShotReport_OnCan(&frame);
    }
    CalControl_Service();
    if (s_app_private.restart_after_stop && (AdcStream_State() == ADC_STREAM_STOPPED)) {
        s_app_private.restart_after_stop = false;
        App_SetStage(APP_START_SUPPLY);
    }
    if (s_app_private.recheck_after_maintenance && AdcStream_IsRunning()) {
        s_app_private.recheck_after_maintenance = false;
        s_app_private.boot_started = false;
        s_app_private.boot_complete = false;
        App_SetStage(APP_START_SELFTEST);
    }
    if (s_app_private.boot_complete && AdcStream_IsRunning() &&
        (s_app_private.boot_segment != s_adc.segment)) {
        App_Invalidate();
        App_SetStage(APP_START_SELFTEST);
    }
    App_StartupService();
    GateApp_Service(App_GateQualified());
    {
        gate_marker_env_t marker_env;
        App_MarkerEnv(&marker_env);
        GateMarker_Service(&marker_env);
    }
    App_DebugCommand();
    s_app.hardware_ready = (PowerMonitor_IsQualified() && AdcStream_FrontendReady() &&
                            AdcStream_IsRunning() && (s_app.boot_status == 1U))
                               ? 1U
                               : 0U;
    s_app.dark_cal_valid = (s_cal.valid && s_cal.phase == STARTUP_CAL_DARK && !s_emitter.enabled) ? 1U : 0U;
    s_app.light_cal_valid = (s_cal.valid && s_cal.phase == STARTUP_CAL_LIGHT && EmitterPwm_IsEnabled()) ? 1U : 0U;
    s_app.highpass_cal_valid = s_hpcal.valid;
    s_app.measurement_ready = s_gate.measurement_ready;
    s_app.communication_ready = (CanRaw_IsReady() && (s_can.bus_off == 0U)) ? 1U : 0U;
    s_app.ready_mask =
        (PowerMonitor_IsQualified() ? APP_READY_POWER : 0U) | (AdcStream_IsCoreReady() ? APP_READY_ADC : 0U) |
        (AdcStream_FrontendReady() ? APP_READY_FRONTEND : 0U) |
        (SampleClock_IsQualified() ? APP_READY_CLOCK : 0U) | (s_app.hardware_ready ? APP_READY_STREAM : 0U) |
        (s_app.analog_ready ? APP_READY_ANALOG : 0U) | (s_app.dark_cal_done ? APP_READY_DARK : 0U) |
        (AnalogOut_ThresholdSettled() ? APP_READY_DAC : 0U) |
        (s_app.light_cal_valid ? APP_READY_LIGHT : 0U) | (EmitterPwm_IsEnabled() ? APP_READY_EMITTER : 0U) |
        (s_app.highpass_cal_valid ? APP_READY_HIGHPASS : 0U);
    s_app.pending_mask = APP_READY_REQUIRED & ~s_app.ready_mask;
    s_app.state = (uint32_t)AdcStream_State();
    s_app.communication_faults = ((s_can.startup_state == CAN_RAW_FAILED) || (s_can.bus_off != 0U) ||
                                  ((s_board.failed_mask & (1UL << BOARD_BOOT_CAN)) != 0U) ||
                                  ((s_app.config_faults & BOARD_CONFIG_CAN) != 0U))
                                     ? APP_FAULT_COMMUNICATION
                                     : 0U;
    s_app.local_faults = (s_app.config_faults & ~BOARD_CONFIG_CAN) | s_app_private.failure_faults;
    if (AdcStream_State() == ADC_STREAM_FAULT)
        s_app.local_faults |= APP_FAULT_ADC_STREAM;
    if ((s_power.timeouts != 0U) && !PowerMonitor_IsQualified())
        s_app.local_faults |= APP_FAULT_POWER_TIMEOUT;
    if (s_clock.probe_state == SAMPLE_CLOCK_PROBE_TIMEOUT)
        s_app.local_faults |= APP_FAULT_CLOCK_TIMEOUT;
    s_app.faults = s_app.local_faults | s_app.communication_faults;
    s_app.fault_history |= s_app.faults;
    s_app.startup_timeouts = s_power.timeouts + s_clock.timeouts;
    if ((s_app.local_faults & (APP_FAULT_POWER_TIMEOUT | APP_FAULT_CLOCK_TIMEOUT)) != 0U)
        s_app.timeout_mask = s_app.pending_mask;
    s_app.clock_probe_ticks = s_clock.probe_ticks;
    s_app.clock_probe_ms = s_clock.probe_ms;
    if (!s_app_private.startup_complete)
        s_app.startup_elapsed_ms = now - s_app_private.started_ms;
    s_app.stage_elapsed_ms = now - s_app_private.stage_ms;
    if (!PowerMonitor_IsQualified() || (AdcStream_State() == ADC_STREAM_FAULT)) {
        if(GateApp_IsOccupying()||s_gate.mode!=GATE_MODE_OFF)GateApp_LeaveMeasurement(true);
        EmitterPwm_Disable();
        if ((s_app.config_faults & BOARD_CONFIG_PULSE_DMA) == 0U)
            PulseOut_CancelAll();
        (void)AnalogOut_EnableComparator(false);
    }
    if (s_app_private.tick_pending != 0U) {
        uint32_t saved = Board_IrqSave();
        s_app_private.tick_pending = 0U;
        Board_IrqRestore(saved);
        BoardLed_Service();
        if (s_app.local_faults != 0U)
            BoardLed_SetStatus(((now / BOARD_LED_FAULT_BLINK_MS) & 1U) != 0U);
        else if (s_app.light_cal_valid != 0U)
            BoardLed_SetStatus(true);
        else
            BoardLed_SetStatus(((now / BOARD_LED_IDLE_BLINK_MS) & 1U) != 0U);
    }
}
void App_OnTick1ms(void)
{
    if (s_app_private.initialized)
        s_app_private.tick_pending = 1U;
}
