#include "main_app.h"
#include "adc_stream.h"
#include "analog_out.h"
#include "board_led.h"
#include "can_raw.h"
#include "emitter_pwm.h"
#include "power_monitor.h"
#include "pulse_out.h"
#include "sample_clock.h"
#include "startup_cal.h"
#include "startup_config.h"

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
    uint32_t reference[10], reference_count;
    uint32_t boot_ms, boot_samples, boot_errors, boot_segment;
    uint32_t source, failure_faults;
    bool supply_started, task_started, task_expired, auto_cal, skip_analog;
    bool formal_requested, frontend_started, stream_requested;
    bool clock_requested, boot_started, boot_complete;
    bool restart_after_stop, recheck_after_maintenance, startup_complete;
    bool diag_done, user_diagnostic_running;
    app_diag_owner_t diag_owner;
    adc_diagnostic_t diagnostic;
} main_app_private_t;
static main_app_private_t s_app_private;
volatile main_app_metrics_t s_app;
#if APP_ANALOG_CHECK_BYPASS
const char g_firmware_version[] __attribute__((section(".firmware_info"), used)) = "0.1.9-analog-bypass";
#else
const char g_firmware_version[] __attribute__((section(".firmware_info"), used)) = "0.1.9-analog-check";
#endif
const char g_firmware_build[] __attribute__((section(".firmware_info"), used)) = __DATE__ " " __TIME__;

static void App_SetStage(app_startup_stage_t stage)
{
    if (s_app.startup_stage != (uint32_t)stage) {
        s_app.startup_stage = (uint32_t)stage;
        s_app_private.stage_ms = HAL_GetTick();
    }
}
static void App_Failure(uint32_t fault, uint32_t reason)
{
    s_app_private.failure_faults |= fault;
    if (s_app.failure_reason == 0U) {
        s_app.failure_stage = s_app.startup_stage;
        s_app.failure_reason = reason;
    }
}
static bool App_LocalConfigured(void)
{
    return (s_app.config_faults & BOARD_CONFIG_ACQUISITION) == 0U;
}
static uint32_t App_StreamErrors(void)
{
    return s_adc.overruns + s_adc.dma_errors + s_adc.clock_errors + s_adc.read_dropped;
}
static void App_InvalidateCalibration(void)
{
    StartupCal_Cancel(STARTUP_CAL_REASON_CONDITION);
    s_app.dark_cal_valid = s_app.analog_ready = 0U;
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
    s_app_private.skip_analog = false;
    s_app_private.reference_count = 0U;
    s_app_private.source = source;
    s_app.calibration_source = source;
    s_app.analog_bypass_active = s_app.analog_check_faults = 0U;
    s_app_private.failure_faults &= ~(1UL << 22);
    StartupCal_Cancel(STARTUP_CAL_REASON_CONDITION);
    s_app.analog_ready = s_app.dark_cal_valid = 0U;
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
                                   .resolution_bits = 12U,
                                   .oversampling_ratio = 4U,
                                   .oversampling_shift = 2U,
                                   .sample_cycles_x10 = 125U,
                                   .channel = BOARD_ADC_STREAM_NUMBER,
                                   .differential = 1U,
                                   .zero_code = BOARD_ADC_ZERO_CODE};
}
static void App_Stats(const driver_sample_stats_t *stats, void *context)
{
    (void)context;
    StartupCal_AddStats(stats);
}

static bool App_RequestDiagnostic(app_diag_owner_t owner, uint32_t mask)
{
    if ((s_app_private.diag_owner != APP_DIAG_NONE) ||
        !Board_DeadlineReached(HAL_GetTick(), s_app_private.next_diag_ms))
        return false;
    if (AdcStream_DiagnosticRequest(mask) != BOARD_OK)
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
    uint32_t center = 4095U * d->vdda_mv;
    uint32_t margin = 8190U * BOARD_ADC_COMMON_MODE_MV;
    uint32_t low = (d->minimum[0] + d->minimum[1]) * d->vdda_mv;
    uint32_t high = (d->maximum[0] + d->maximum[1]) * d->vdda_mv;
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
    s_app.diag_opamp_csr = d.opamp_csr;
    s_app.diag_ms = now;
    if ((s_app.diag_valid_mask & ADC_DIAGNOSTIC_CH5) != 0U) {
        s_app.diag_ch5 = d.sample[0];
        s_app.diag_ch5_ms = now;
    }
    if ((s_app.diag_valid_mask & ADC_DIAGNOSTIC_CH6) != 0U) {
        s_app.diag_ch6 = d.sample[1];
        s_app.diag_ch6_ms = now;
    }
    if ((s_app.diag_valid_mask & ADC_DIAGNOSTIC_CH8) != 0U) {
        s_app.diag_ch8 = d.sample[2];
        s_app.diag_ch8_ms = now;
    }
    if ((s_app.diag_valid_mask & ADC_DIAGNOSTIC_VREFINT) != 0U) {
        s_app.diag_vrefint = d.sample[3];
        s_app.diag_vrefint_ms = now;
    }
    if ((s_app.diag_valid_mask & ADC_DIAGNOSTIC_DIFF5) != 0U) {
        s_app.diag_diff5 = d.sample[4];
        s_app.diag_diff5_ms = now;
        s_app.diag_diff_uv = (int32_t)(((int64_t)d.sample[4] - (int64_t)BOARD_ADC_ZERO_CODE) *
                                      (d.vdda_mv != 0U ? d.vdda_mv : s_app.vdda_mv) * 1000 / 2048);
    }
    if ((s_app.diag_valid_mask & (ADC_DIAGNOSTIC_CH5 | ADC_DIAGNOSTIC_CH6 | ADC_DIAGNOSTIC_VREFINT)) ==
        (ADC_DIAGNOSTIC_CH5 | ADC_DIAGNOSTIC_CH6 | ADC_DIAGNOSTIC_VREFINT)) {
        s_app.common_mode_mv = ((d.sample[0] + d.sample[1]) * d.vdda_mv + 4095U) / 8190U;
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
        uint32_t reference = (d->sample[0] * d->vdda_mv + 2047U) / 4095U;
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
        for (i = 0U; i <= 1U; ++i)
            if ((d->minimum[i] < s_app_private.config.clip_low) ||
                (d->maximum[i] > s_app_private.config.clip_high))
                checks |= APP_ANALOG_INPUT_RANGE;
        if (!App_CommonModeInRange(d))
            checks |= APP_ANALOG_COMMON_MODE;
        if ((d->minimum[4] < s_app_private.config.clip_low) ||
            (d->maximum[4] > s_app_private.config.clip_high))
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
        if (APP_ANALOG_CHECK_BYPASS != 0) {
            /* 显式台架构建只放行RAW，保留未通过证据，不能伪造analog_ready。 */
            s_app.analog_bypass_active = 1U;
            s_app.analog_bypassed_faults |= checks;
            s_app.analog_ready = s_app.dark_cal_valid = 0U;
            s_app_private.auto_cal = false;
            s_app_private.skip_analog = true;
            StartupCal_Cancel(STARTUP_CAL_REASON_CONDITION);
            s_app_private.clock_requested = false;
            App_SetStage(APP_START_CLOCK);
            return;
        }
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
        App_Failure(1UL << 22, STARTUP_CAL_REASON_TIMEOUT);
        if (s_app_private.diag_owner == APP_DIAG_ANALOG)
            (void)AdcStream_CancelDiagnostic();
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
    switch ((app_startup_stage_t)s_app.startup_stage) {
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
            App_Failure(1UL << 18, BOARD_ERROR);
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
            board_result_t analog = AnalogOut_Init();
            if (analog != BOARD_OK)
                App_Failure(1UL << 16, (uint32_t)analog);
            if (AdcStream_Prepare() != BOARD_OK) {
                App_Failure(1UL << 18, BOARD_ERROR);
                App_SetStage(APP_START_FAULT);
                break;
            }
            s_app_private.frontend_started = true;
        }
        if (AdcStream_FrontendReady()) {
            s_app_private.next_diag_ms = now;
            s_app_private.clock_requested = false;
            App_SetStage(s_app_private.skip_analog ? APP_START_CLOCK : APP_START_ANALOG);
        }
        break;
    case APP_START_ANALOG:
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
            board_result_t result = AdcStream_Start();
            if (result == BOARD_OK)
                s_app_private.stream_requested = true;
            else if (result != BOARD_BUSY) {
                App_Failure(1UL << 18, (uint32_t)result);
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
            uint64_t expected = (uint64_t)(now - s_app_private.boot_ms) * (BOARD_SAMPLE_HZ / 1000UL);
            s_app.boot_samples = s_adc.samples - s_app_private.boot_samples;
            s_app.boot_status = ((s_app.boot_samples >= expected * 9U / 10U) &&
                                 (s_app.boot_samples <= expected * 11U / 10U) &&
                                 (s_app_private.boot_errors == App_StreamErrors()) &&
                                 (s_app_private.boot_segment == s_adc.segment))
                                    ? 1U
                                    : 2U;
            s_app_private.boot_complete = true;
            if (s_app.boot_status == 2U) {
                App_Failure(1UL << 20, BOARD_ERROR);
                (void)AdcStream_Stop();
                App_SetStage(APP_START_FAULT);
            } else if (s_app_private.auto_cal && (s_app.analog_ready != 0U)) {
                startup_cal_context_t c = App_CalContext();
                if (StartupCal_Request(&s_app_private.config, &c, true, s_app_private.task_started_ms))
                    App_SetStage(APP_START_DARK_CAL);
                else {
                    App_Failure(1UL << 22, STARTUP_CAL_REASON_INVALID);
                    App_SetStage(APP_START_RAW);
                }
            } else
                App_SetStage(APP_START_RAW);
        }
        break;
    case APP_START_DARK_CAL:
    case APP_START_DARK_READY: {
        startup_cal_context_t c = App_CalContext();
        bool conditions = PowerMonitor_IsQualified() && AdcStream_IsRunning() && (s_app.analog_ready != 0U) &&
                          (s_emitter.enabled == 0U);
        StartupCal_Service(now, &c, conditions);
        if (StartupCal_GetStatus() == STARTUP_CAL_VALID) {
            s_app_private.auto_cal = false;
            App_SetStage(APP_START_DARK_READY);
            if (!s_app_private.startup_complete) {
                s_app.startup_elapsed_ms = now - s_app_private.started_ms;
                s_app_private.startup_complete = true;
            }
        } else if ((StartupCal_GetStatus() == STARTUP_CAL_FAILED) ||
                   (StartupCal_GetStatus() == STARTUP_CAL_CANCELLED)) {
            s_app_private.auto_cal = false;
            App_SetStage(APP_START_RAW);
        }
        break;
    }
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
    switch (command) {
    case 1U:
        result = AdcStream_Recover();
        if (result == BOARD_OK) {
            App_Invalidate();
            s_app_private.skip_analog = false;
            s_app_private.frontend_started = false;
            s_app_private.failure_faults &= ~((1UL << 18) | (1UL << 20));
            s_app_private.diag_owner = APP_DIAG_NONE;
            s_app_private.diag_done = false;
            App_SetStage(APP_START_ADC);
        }
        break;
    case 2U:
        if (s_app_private.diag_owner != APP_DIAG_NONE)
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
    case 3U:
        result = arg0 <= 4095U ? AnalogOut_SetThreshold((uint16_t)arg0) : BOARD_INVALID;
        break;
    case 4U:
        result = ((s_app.config_faults & BOARD_CONFIG_PWM) == 0U) ? EmitterPwm_Configure(arg0, arg1)
                                                                  : BOARD_NOT_READY;
        break;
    case 5U:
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
    case 6U:
        EmitterPwm_Disable();
        result = BOARD_OK;
        break;
    case 7U:
        if (PowerMonitor_IsQualified() && AdcStream_IsRunning() && (s_app.boot_status == 1U) &&
            ((s_app.config_faults & BOARD_CONFIG_PULSE_DMA) == 0U) && (arg0 < 2U) &&
            (SampleClock_Capture(&ticks, NULL, NULL) == BOARD_OK))
            result = PulseOut_Schedule((pulse_channel_t)arg0, ticks + arg1);
        else
            result = BOARD_NOT_READY;
        break;
    case 8U:
        result = ((arg0 == 0U) || (PowerMonitor_IsQualified() && AdcStream_FrontendReady()))
                     ? AnalogOut_EnableComparator(arg0 != 0U)
                     : BOARD_NOT_READY;
        break;
    case 9U:
        result = AdcStream_Stop();
        if (result == BOARD_OK) {
            App_Invalidate();
            App_SetStage(APP_START_STOPPED);
        }
        break;
    case 10U:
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
    case 11U:
        BoardLed_ConfirmEvent();
        result = BOARD_OK;
        break;
    case 12U:
        if (arg0 <= 0x7FFU) {
            can_raw_frame_t frame = {.id = (uint16_t)arg0, .dlc = 4U};
            uint32_t i;
            for (i = 0U; i < 4U; ++i)
                frame.data[i] = (uint8_t)(arg1 >> (i * 8U));
            result = CanRaw_Send(&frame);
        }
        break;
    case 13U: {
        startup_config_t requested = s_startup_config;
        if (arg0 != 1U)
            result = BOARD_INVALID;
        else if ((s_emitter.enabled != 0U) || !PowerMonitor_IsQualified() || !AdcStream_IsCoreReady())
            result = BOARD_NOT_READY;
        else if (s_app_private.diag_owner != APP_DIAG_NONE)
            result = BOARD_BUSY;
        else if (!StartupConfig_Validate(&requested))
            result = BOARD_INVALID;
        else {
            result = AdcStream_IsRunning()
                         ? AdcStream_Stop()
                         : ((AdcStream_State() == ADC_STREAM_STOPPED) ? BOARD_OK : BOARD_BUSY);
            if (result == BOARD_OK) {
                s_app_private.config = requested;
                ++s_app.config_generation;
                App_Invalidate();
                App_NewTask(2U);
                App_ResetSupply();
                s_app_private.restart_after_stop = true;
                App_SetStage(APP_START_STOPPED);
            }
        }
        break;
    }
    case 14U:
        StartupCal_Cancel(STARTUP_CAL_REASON_CANCELLED);
        s_app_private.auto_cal = false;
        s_app_private.skip_analog = true;
        if (s_app_private.diag_owner == APP_DIAG_ANALOG)
            (void)AdcStream_CancelDiagnostic();
        if (AdcStream_IsRunning())
            App_SetStage(APP_START_RAW);
        result = BOARD_OK;
        break;
    default:
        break;
    }
    s_app.command_result = (uint32_t)result;
}

void App_Init(void)
{
    startup_config_t defaults;
    s_app.analog_bypass_enabled = APP_ANALOG_CHECK_BYPASS;
    /* 上下文与消费者在应用运行中断启用之前就绪。TIM7的HAL计时不能停止。 */
    s_app.reset_csr = s_board.early_valid ? s_board.reset_csr : RCC->CSR;
    __HAL_RCC_CLEAR_RESET_FLAGS();
    StartupConfig_Defaults(&defaults);
    s_startup_config = defaults;
    (void)App_ReadConfig();
    StartupCal_Init();
    AdcStream_SetStatsObserver(App_Stats, NULL);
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
    App_NewTask(1U);
    s_app_private.last_loop_cycles = DWT->CYCCNT;
    s_app_private.initialized = true;
    Board_BootMark(BOARD_BOOT_APP);
}

void App_Loop(void)
{
    uint32_t now = HAL_GetTick();
    uint32_t elapsed = (DWT->CYCCNT - s_app_private.last_loop_cycles) / (BOARD_CORE_HZ / 1000000UL);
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
    if (CanRaw_Receive(&frame) == BOARD_OK)
        s_app.last_rx_id = frame.id;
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
    App_DebugCommand();
    s_app.hardware_ready = (PowerMonitor_IsQualified() && AdcStream_FrontendReady() &&
                            AdcStream_IsRunning() && (s_app.boot_status == 1U))
                               ? 1U
                               : 0U;
    s_app.dark_cal_valid = s_cal.valid;
    s_app.measurement_ready = 0U;
    s_app.communication_ready = (CanRaw_IsReady() && (s_can.bus_off == 0U)) ? 1U : 0U;
    s_app.ready_mask =
        (PowerMonitor_IsQualified() ? APP_READY_POWER : 0U) | (AdcStream_IsCoreReady() ? APP_READY_ADC : 0U) |
        (AdcStream_FrontendReady() ? APP_READY_FRONTEND : 0U) |
        (SampleClock_IsQualified() ? APP_READY_CLOCK : 0U) | (s_app.hardware_ready ? APP_READY_STREAM : 0U) |
        (s_app.analog_ready ? APP_READY_ANALOG : 0U) | (s_cal.valid ? APP_READY_DARK : 0U) |
        (AnalogOut_ThresholdSettled() ? APP_READY_DAC : 0U);
    s_app.pending_mask = APP_READY_ALL & ~s_app.ready_mask;
    s_app.state = (uint32_t)AdcStream_State();
    s_app.communication_faults = ((s_can.startup_state == CAN_RAW_FAILED) || (s_can.bus_off != 0U) ||
                                  ((s_board.failed_mask & (1UL << BOARD_BOOT_CAN)) != 0U) ||
                                  ((s_app.config_faults & BOARD_CONFIG_CAN) != 0U))
                                     ? (1UL << 17)
                                     : 0U;
    s_app.local_faults = (s_app.config_faults & ~BOARD_CONFIG_CAN) | s_app_private.failure_faults;
    if (AdcStream_State() == ADC_STREAM_FAULT)
        s_app.local_faults |= 1UL << 19;
    if ((s_power.timeouts != 0U) && !PowerMonitor_IsQualified())
        s_app.local_faults |= 1UL << 21;
    if (s_clock.probe_state == 3U)
        s_app.local_faults |= 1UL << 23;
    s_app.faults = s_app.local_faults | s_app.communication_faults;
    s_app.fault_history |= s_app.faults;
    s_app.startup_timeouts = s_power.timeouts + s_clock.timeouts;
    if ((s_app.local_faults & ((1UL << 21) | (1UL << 23))) != 0U)
        s_app.timeout_mask = s_app.pending_mask;
    s_app.clock_probe_ticks = s_clock.probe_ticks;
    s_app.clock_probe_ms = s_clock.probe_ms;
    if (!s_app_private.startup_complete)
        s_app.startup_elapsed_ms = now - s_app_private.started_ms;
    s_app.stage_elapsed_ms = now - s_app_private.stage_ms;
    if (!PowerMonitor_IsQualified() || (AdcStream_State() == ADC_STREAM_FAULT)) {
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
            BoardLed_SetStatus(((now / 100U) & 1U) != 0U);
        else if (s_cal.valid != 0U)
            BoardLed_SetStatus(true);
        else
            BoardLed_SetStatus(((now / 500U) & 1U) != 0U);
    }
}
void App_OnTick1ms(void)
{
    if (s_app_private.initialized)
        s_app_private.tick_pending = 1U;
}
