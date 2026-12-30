#include "adc_stream.h"
#include "emitter_pwm.h"
#include "power_monitor.h"
#include "pulse_out.h"
#include "sample_clock.h"

typedef enum {
    ADC_JOB_NONE = 0,
    ADC_JOB_REGULATOR,
    ADC_JOB_CAL_START,
    ADC_JOB_CAL_WAIT,
    ADC_JOB_CAL_GUARD,
    ADC_JOB_ENABLE,
    ADC_JOB_READY,
    ADC_JOB_STOP_WAIT,
    ADC_JOB_DISABLE_WAIT,
    ADC_JOB_DIAG_CONFIG,
    ADC_JOB_DIAG_PATH,
    ADC_JOB_DIAG_WAIT,
    ADC_JOB_DIAG_DISABLE,
    ADC_JOB_RESTORE,
    ADC_JOB_CLOCK_WAIT
} adc_job_t;
typedef enum {
    ADC_ACTION_STOP = 0,
    ADC_ACTION_CALIBRATE,
    ADC_ACTION_DIAGNOSTIC,
    ADC_ACTION_STREAM,
    ADC_ACTION_RESTORE
} adc_action_t;
typedef enum { ADC_READY_CORE = 0, ADC_READY_STREAM, ADC_READY_DIAGNOSTIC } adc_ready_action_t;
static volatile uint16_t s_ring[BOARD_ADC_RING_SIZE] __attribute__((section(".adc_dma"), aligned(4), used));
typedef struct {
    adc_stream_state_t state;
    adc_job_t job;
    adc_action_t action;
    adc_ready_action_t ready_action;
    ADC_InitTypeDef normal_init;
    bool have_template, calibration_valid, needs_reset;
    bool calibrating_differential;
    bool opamp_started, frontend_ready;
    bool diagnostic_active, diagnostic_ready, diagnostic_resume, restore_failed;
    bool diagnostic_discard, diagnostic_first, conversion_seen;
    uint32_t diagnostic_index, diagnostic_count, diagnostic_sum;
    uint32_t last_conversion_cycles, last_conversion_ms, frontend_deadline_cycles;
    adc_diagnostic_t diagnostic;
    driver_cursor_t cursor;
    uint64_t consumer, run_start_ticks;
    uint32_t job_deadline_ms, job_deadline_cycles;
    uint32_t previous_poll_cycles, previous_poll_ms, progress_ms, segment;
    volatile uint32_t irq_error;
    uint32_t stats_count, stats_sum, stats_min, stats_max;
    uint64_t stats_square;
    adc_stats_observer_t observer;
    void *observer_context;
    uint32_t observe_ms, observed_remaining;
    uint64_t observed_ticks;
    bool observations_valid, snapshot_observed;
} adc_stream_private_t;
static adc_stream_private_t s_adc_private = {.stats_min = 4095U};
volatile adc_stream_metrics_t s_adc = {.last_min = 4095U};
_Static_assert(sizeof(s_ring) == 16384U, "ADC ring must remain 16 KiB");
_Static_assert(BOARD_ADC_RING_SIZE > BOARD_ADC_READ_GUARD + BOARD_ADC_SLICE_SIZE, "ADC history is too small");
static void AdcStream_Run(void);
static void AdcStream_AfterDisable(void);
static void AdcStream_ObserveOpamp(void)
{
    uint32_t csr = OPAMP1->CSR;
    uint32_t mode = (csr & OPAMP_CSR_OPAMODE) >> OPAMP_CSR_OPAMODE_Pos;
    uint32_t mask = OPAMP_CSR_OPAMPxEN | OPAMP_CSR_OPALPM | OPAMP_CSR_OPAMODE | OPAMP_CSR_VPSEL |
                    OPAMP_CSR_CALON | OPAMP_CSR_USERTRIM | OPAMP1_CSR_OPARANGE;
    uint32_t expected = hopamp1.Init.Mode | hopamp1.Init.PowerMode | hopamp1.Init.PowerSupplyRange |
                        hopamp1.Init.NonInvertingInput | hopamp1.Init.UserTrimming |
                        (s_adc_private.opamp_started ? OPAMP_CSR_OPAMPxEN : 0U);
    if (hopamp1.Init.Mode != OPAMP_FOLLOWER_MODE) {
        mask |= OPAMP_CSR_VMSEL;
        expected |= hopamp1.Init.InvertingInput;
    }
    if (hopamp1.Init.Mode == OPAMP_PGA_MODE) {
        mask |= OPAMP_CSR_PGGAIN;
        expected |= hopamp1.Init.PgaGain;
    }
    /* 仅读回，不修正路由；保留实际寄存器与软件期望的差异供台架定位。 */
    s_adc.opamp_csr = csr;
    s_adc.opamp_expected_csr = expected;
    s_adc.opamp_config_mask = mask;
    s_adc.opamp_config_matches = ((csr & mask) == (expected & mask)) ? 1U : 0U;
    s_adc.opamp_mode = mode;
    s_adc.opamp_pga_gain = (mode == 2U) ? (2U << ((csr & OPAMP_CSR_PGGAIN) >> 4U)) : 0U;
    s_adc.opamp_vm_sel = (csr & OPAMP_CSR_VMSEL) >> OPAMP_CSR_VMSEL_Pos;
    s_adc.opamp_vp_sel = (csr & OPAMP_CSR_VPSEL) >> OPAMP_CSR_VPSEL_Pos;
    s_adc.adc_difsel = ADC1->DIFSEL;
    s_adc.stream_channel = BOARD_ADC_STREAM_NUMBER;
    s_adc.stream_differential = 1U;
    s_adc_private.observe_ms = HAL_GetTick();
    s_adc_private.observations_valid = true;
}
static void AdcStream_DisableDma(void)
{
    if (hdma_adc1.Instance != NULL)
        __HAL_DMA_DISABLE(&hdma_adc1);
}
static bool AdcStream_JobExpired(void)
{
    return Board_DeadlineReached(HAL_GetTick(), s_adc_private.job_deadline_ms);
}
static void AdcStream_Deadline(void)
{
    s_adc_private.job_deadline_ms = HAL_GetTick() + BOARD_ADC_TIMEOUT_MS;
}
static bool AdcStream_CycleReady(void)
{
    return (int32_t)(DWT->CYCCNT - s_adc_private.job_deadline_cycles) >= 0;
}
static void AdcStream_CycleGuard(uint32_t us)
{
    s_adc_private.job_deadline_cycles = DWT->CYCCNT + us * (BOARD_CORE_HZ / 1000000UL);
    AdcStream_Deadline();
}
void AdcStream_SetStatsObserver(adc_stats_observer_t observer, void *context)
{
    s_adc_private.observer = observer;
    s_adc_private.observer_context = context;
}

static void AdcStream_FinishDiagnostic(void)
{
    s_adc_private.diagnostic.pending_mask |=
        s_adc_private.diagnostic.channel_mask & ~s_adc_private.diagnostic.completed_mask;
    s_adc_private.diagnostic.opamp_csr = OPAMP1->CSR;
    s_adc_private.diagnostic.segment = s_adc_private.segment;
    if (s_adc_private.restore_failed)
        s_adc_private.diagnostic.result = BOARD_ERROR;
    else if (s_adc_private.diagnostic.result == BOARD_BUSY)
        s_adc_private.diagnostic.result = BOARD_OK;
    if ((s_adc_private.diagnostic.channel_mask & ADC_DIAGNOSTIC_VREFINT) != 0U) {
        uint32_t factory = Board_VrefintCalibration(), value = s_adc_private.diagnostic.sample[3];
        if ((factory == 0U) || (factory > 4095U) || (value == 0U) || (value >= 4095U)) {
            s_adc_private.diagnostic.pending_mask |= ADC_DIAGNOSTIC_VREFINT;
            s_adc_private.diagnostic.result = BOARD_ERROR;
        } else
            s_adc_private.diagnostic.vdda_mv = (3000U * factory + value / 2U) / value;
    }
    s_adc_private.diagnostic_ready = true;
    s_adc_private.diagnostic_active = false;
}
static void AdcStream_Fault(adc_fault_reason_t reason)
{
    if (s_adc_private.state != ADC_STREAM_FAULT) {
        /* 在停钟、关闭DMA之前保存。后续IRQ不能覆盖最先发生的连续性故障。 */
        s_adc.failure_stage = s_adc.startup_stage;
        s_adc.fault_reason = (uint32_t)reason;
        s_adc.fault_ms = HAL_GetTick();
        s_adc.fault_segment = s_adc_private.segment;
        s_adc.fault_adc_cr = ADC1->CR;
        s_adc.fault_adc_isr = ADC1->ISR;
        s_adc.fault_adc_cfgr = ADC1->CFGR;
        s_adc.fault_hal_error = hadc1.ErrorCode;
        s_adc.fault_dma_ccr = hdma_adc1.Instance ? hdma_adc1.Instance->CCR : 0U;
        s_adc.fault_dma_cndtr = hdma_adc1.Instance ? hdma_adc1.Instance->CNDTR : 0U;
        s_adc.fault_tim1_cnt = TIM1->CNT;
        s_adc.fault_tim15_cnt = TIM15->CNT;
        s_adc.fault_tim2_cr1 = TIM2->CR1;
        s_adc.fault_opamp_csr = OPAMP1->CSR;
        s_adc.fault_progress_age_ms = HAL_GetTick() - s_adc_private.progress_ms;
        s_adc.fault_poll_age_ms = HAL_GetTick() - s_adc_private.previous_poll_ms;
        s_adc.fault_written = s_adc_private.cursor.written;
        s_adc.fault_snapshot_valid =
            (s_adc_private.snapshot_observed && (reason >= ADC_FAULT_CLOCK_SNAPSHOT_STALL) &&
             (reason <= ADC_FAULT_SAMPLE_RANGE))
                ? 1U
                : 0U;
        s_adc.fault_observed_ticks = s_adc_private.observed_ticks;
        s_adc.fault_observed_remaining = s_adc_private.observed_remaining;
    }
    SampleClock_Stop();
    SampleClock_Invalidate();
    PulseOut_CancelAll();
    EmitterPwm_Disable();
    ADC1->IER = 0U;
    CLEAR_BIT(ADC1->CFGR, ADC_CFGR_DMAEN);
    AdcStream_DisableDma();
    s_adc_private.state = ADC_STREAM_FAULT;
    s_adc_private.job = ADC_JOB_NONE;
    s_adc.core_ready = 0U;
    if (s_adc_private.diagnostic_active) {
        s_adc_private.restore_failed = true;
        AdcStream_FinishDiagnostic();
    }
}
bool AdcStream_IsCoreReady(void)
{
    bool ready = s_adc_private.calibration_valid && (s_adc_private.state != ADC_STREAM_FAULT) &&
                 ((ADC1->CR & (ADC_CR_ADVREGEN | ADC_CR_DEEPPWD | ADC_CR_ADCAL)) == ADC_CR_ADVREGEN) &&
                 PowerMonitor_CanUseAdc();
    s_adc.core_ready = ready ? 1U : 0U;
    return ready;
}
static board_result_t AdcStream_Channel(uint32_t channel, bool diagnostic, bool differential)
{
    ADC_ChannelConfTypeDef c = {0};
    c.Channel = channel;
    c.Rank = ADC_REGULAR_RANK_1;
    c.SamplingTime = diagnostic ? ADC_SAMPLETIME_247CYCLES_5 : ADC_SAMPLETIME_12CYCLES_5;
    c.SingleDiff = differential ? ADC_DIFFERENTIAL_ENDED : ADC_SINGLE_ENDED;
    c.OffsetNumber = ADC_OFFSET_NONE;
    return HAL_ADC_ConfigChannel(&hadc1, &c) == HAL_OK ? BOARD_OK : BOARD_ERROR;
}
static void AdcStream_AnalogPins(bool diagnostics)
{
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin = ADC_IR_RX_NN_Pin | ADC_IR_RX_NP_Pin;
    gpio.Mode = diagnostics ? GPIO_MODE_ANALOG_ADC_CONTROL : GPIO_MODE_ANALOG;
    gpio.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &gpio);
}
static bool AdcStream_Configure(bool diagnostic)
{
    /* 已等内部稳压器且确认ADC禁用，避免HAL_Init内隐含忙等。 */
    if (((ADC1->CR & (ADC_CR_ADEN | ADC_CR_ADSTART | ADC_CR_ADCAL | ADC_CR_DEEPPWD)) != 0U) ||
        ((ADC1->CR & ADC_CR_ADVREGEN) == 0U))
        return false;
    hadc1.Init = s_adc_private.normal_init;
    if (diagnostic) {
        hadc1.Init.ExternalTrigConv = ADC_SOFTWARE_START;
        hadc1.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
        hadc1.Init.DMAContinuousRequests = DISABLE;
    }
    hadc1.State = HAL_ADC_STATE_READY;
    hadc1.Lock = HAL_UNLOCKED;
    hadc1.ErrorCode = HAL_ADC_ERROR_NONE;
    AdcStream_AnalogPins(diagnostic);
    /* 先解除CH5对PA1的差分占用，才允许单独诊断CH6；每次都在ADEN=0时切换。 */
    return (HAL_ADC_Init(&hadc1) == HAL_OK) &&
           (AdcStream_Channel(BOARD_ADC_STREAM_CHANNEL, diagnostic, !diagnostic) == BOARD_OK);
}
static void AdcStream_PowerCore(void)
{
    if (s_adc_private.needs_reset) {
        Board_ResetAdc();
        ++s_adc.resets;
        s_adc_private.needs_reset = false;
    }
    CLEAR_BIT(ADC1->CR, ADC_CR_DEEPPWD);
    SET_BIT(ADC1->CR, ADC_CR_ADVREGEN);
    PowerMonitor_Booster(!PowerMonitor_IsQualified());
    s_adc_private.calibration_valid = false;
    s_adc_private.calibrating_differential = false;
    s_adc.core_ready = 0U;
    s_adc.startup_stage = ADC_START_REGULATOR;
    s_adc_private.state = ADC_STREAM_CALIBRATING;
    s_adc_private.job = ADC_JOB_REGULATOR;
    AdcStream_CycleGuard(PowerMonitor_IsQualified() ? BOARD_ANALOG_SETTLE_US : 300U);
}
static void AdcStream_RequestStop(adc_action_t action)
{
    SampleClock_Stop();
    PulseOut_CancelAll();
    EmitterPwm_Disable();
    ADC1->IER = 0U;
    s_adc_private.action = action;
    if ((ADC1->CR & ADC_CR_ADSTART) != 0U)
        SET_BIT(ADC1->CR, ADC_CR_ADSTP);
    s_adc_private.state = ADC_STREAM_STOP_PENDING;
    s_adc_private.snapshot_observed = false;
    s_adc_private.job = ADC_JOB_STOP_WAIT;
    AdcStream_Deadline();
}
board_result_t AdcStream_Init(void)
{
    if ((s_adc_private.state != ADC_STREAM_STOPPED) || (s_adc_private.job != ADC_JOB_NONE))
        return BOARD_BUSY;
    if (!PowerMonitor_CanUseAdc())
        return BOARD_NOT_READY;
    s_adc.config_faults = Board_CheckConfiguration();
    if ((s_adc.config_faults & BOARD_CONFIG_ADC_CORE) != 0U)
        return BOARD_INVALID;
    if (!s_adc_private.have_template) {
        if ((s_adc.config_faults & BOARD_CONFIG_ADC) != 0U)
            return BOARD_INVALID;
        s_adc_private.normal_init = hadc1.Init;
        s_adc_private.have_template = true;
    }
    AdcStream_RequestStop(ADC_ACTION_CALIBRATE);
    return BOARD_OK;
}
board_result_t AdcStream_RequestCalibration(void)
{
    if ((s_adc_private.state != ADC_STREAM_STOPPED) || (s_adc_private.job != ADC_JOB_NONE))
        return BOARD_BUSY;
    if (!s_adc_private.have_template || !PowerMonitor_CanUseAdc())
        return BOARD_NOT_READY;
    s_adc_private.calibration_valid = false;
    AdcStream_RequestStop(ADC_ACTION_CALIBRATE);
    return BOARD_OK;
}
board_result_t AdcStream_Prepare(void)
{
    if (!PowerMonitor_IsQualified())
        return BOARD_NOT_READY;
    if (!s_adc_private.opamp_started) {
        if (HAL_OPAMP_Start(&hopamp1) != HAL_OK)
            return BOARD_ERROR;
        s_adc_private.opamp_started = true;
        s_adc_private.frontend_ready = false;
        s_adc_private.frontend_deadline_cycles =
            DWT->CYCCNT + BOARD_ANALOG_SETTLE_US * (BOARD_CORE_HZ / 1000000UL);
    }
    return BOARD_OK;
}
bool AdcStream_FrontendReady(void)
{
    if (!s_adc_private.opamp_started || !PowerMonitor_IsQualified() ||
        ((OPAMP1->CSR & OPAMP_CSR_OPAMPxEN) == 0U))
        return false;
    if ((int32_t)(DWT->CYCCNT - s_adc_private.frontend_deadline_cycles) >= 0)
        s_adc_private.frontend_ready = true;
    return s_adc_private.frontend_ready;
}
board_result_t AdcStream_Start(void)
{
    if ((s_adc_private.state != ADC_STREAM_STOPPED) || (s_adc_private.job != ADC_JOB_NONE))
        return BOARD_BUSY;
    if (!AdcStream_IsCoreReady() || !AdcStream_FrontendReady() || !SampleClock_IsQualified())
        return BOARD_NOT_READY;
    s_adc.config_faults = Board_CheckConfiguration();
    if ((s_adc.config_faults & BOARD_CONFIG_ACQUISITION) != 0U)
        return BOARD_INVALID;
    AdcStream_RequestStop(ADC_ACTION_STREAM);
    return BOARD_OK;
}
board_result_t AdcStream_Stop(void)
{
    if ((s_adc_private.state == ADC_STREAM_STOPPED) && (s_adc_private.job == ADC_JOB_NONE))
        return BOARD_OK;
    if (s_adc_private.state != ADC_STREAM_RUNNING)
        return BOARD_BUSY;
    SampleClock_Invalidate();
    AdcStream_RequestStop(ADC_ACTION_STOP);
    return BOARD_OK;
}
board_result_t AdcStream_Recover(void)
{
    if (s_adc_private.state != ADC_STREAM_FAULT)
        return BOARD_BUSY;
    if (!PowerMonitor_CanUseAdc())
        return BOARD_NOT_READY;
    s_adc_private.diagnostic_active = s_adc_private.diagnostic_ready = false;
    s_adc_private.irq_error = 0U;
    s_adc_private.needs_reset = true;
    s_adc_private.calibration_valid = false;
    /* Fault已禁用本DMA通道；仅复位ADC1，不影响其它DMA通道和DAC。 */
    AdcStream_PowerCore();
    return BOARD_OK;
}

board_result_t AdcStream_GetSnapshot(adc_stream_snapshot_t *snapshot)
{
    uint32_t remaining;
    uint64_t ticks;
    uint64_t triggers;
    uint64_t previous;
    uint32_t now_ms = HAL_GetTick();
    uint32_t now_cycles = DWT->CYCCNT;
    uint32_t interval_us;
    board_result_t result;
    if ((snapshot == NULL) || (s_adc_private.state != ADC_STREAM_RUNNING))
        return BOARD_NOT_READY;
    s_adc_private.snapshot_observed = false;
    result = SampleClock_Capture(&ticks, &hdma_adc1.Instance->CNDTR, &remaining);
    if (result != BOARD_OK) {
        if (result == BOARD_BUSY)
            ++s_adc.snapshot_busy;
        /* 若外部时钟恰停在级联保护边界，不能永久以“快照忙”掩盖停钟。 */
        if ((now_ms - s_adc_private.progress_ms) >= BOARD_CLOCK_STALL_MS) {
            ++s_adc.clock_errors;
            AdcStream_Fault(ADC_FAULT_CLOCK_SNAPSHOT_STALL);
            return BOARD_ERROR;
        }
        return result;
    }
    s_adc_private.snapshot_observed = true;
    s_adc_private.observed_ticks = ticks - s_adc_private.run_start_ticks;
    s_adc_private.observed_remaining = remaining;
    interval_us = (now_cycles - s_adc_private.previous_poll_cycles) / (BOARD_CORE_HZ / 1000000UL);
    if (interval_us > s_adc.poll_max_us)
        s_adc.poll_max_us = interval_us;
    /* ms 看门狗同时覆盖 CYCCNT 的 53.7 秒回绕和整圈丢失。 */
    if (((now_ms - s_adc_private.previous_poll_ms) >= 81U) || (remaining > BOARD_ADC_RING_SIZE)) {
        ++s_adc.clock_errors;
        AdcStream_Fault((remaining > BOARD_ADC_RING_SIZE) ? ADC_FAULT_DMA_REMAINING
                                                          : ADC_FAULT_POLL_INTERVAL);
        return BOARD_ERROR;
    }
    previous = s_adc_private.cursor.written;
    triggers = ticks - s_adc_private.run_start_ticks;
    if (!DriverLogic_Advance(&s_adc_private.cursor, (BOARD_ADC_RING_SIZE - remaining) % BOARD_ADC_RING_SIZE,
                             triggers, BOARD_ADC_RING_SIZE)) {
        ++s_adc.clock_errors;
        AdcStream_Fault(ADC_FAULT_PROGRESS_MISMATCH);
        return BOARD_ERROR;
    }
    if (s_adc_private.cursor.written != previous)
        s_adc_private.progress_ms = now_ms;
    if ((now_ms - s_adc_private.progress_ms) >= BOARD_CLOCK_STALL_MS) {
        ++s_adc.clock_errors;
        AdcStream_Fault(ADC_FAULT_NO_PROGRESS);
        return BOARD_ERROR;
    }
    s_adc_private.previous_poll_cycles = now_cycles;
    s_adc_private.previous_poll_ms = now_ms;
    s_adc.trigger_ticks = (uint32_t)triggers;
    s_adc.dma_written = (uint32_t)s_adc_private.cursor.written;
    snapshot->segment = s_adc_private.segment;
    snapshot->written = s_adc_private.cursor.written;
    snapshot->first_valid = 1U;
    snapshot->trigger_ticks = ticks;
    snapshot->run_start_ticks = s_adc_private.run_start_ticks;
    snapshot->head = s_adc_private.cursor.head;
    snapshot->remaining = remaining;
    snapshot->errors = s_adc_private.irq_error;
    __DMB();
    return BOARD_OK;
}

board_result_t AdcStream_GetView(const adc_stream_snapshot_t *snapshot, uint64_t first, uint32_t count,
                                 adc_stream_view_t *view)
{
    driver_spans_t spans;
    adc_stream_snapshot_t current;
    board_result_t status;
    if ((snapshot == NULL) || (view == NULL) || !AdcStream_IsRunning() ||
        (snapshot->segment != s_adc_private.segment))
        return BOARD_INVALID;
    status = AdcStream_GetSnapshot(&current);
    if (status != BOARD_OK)
        return status;
    if (!DriverLogic_Window(snapshot->written, snapshot->first_valid, first, count, BOARD_ADC_RING_SIZE,
                            BOARD_ADC_READ_GUARD, &spans) ||
        !DriverLogic_Window(current.written, current.first_valid, first, count, BOARD_ADC_RING_SIZE,
                            BOARD_ADC_READ_GUARD, &spans)) {
        ++s_adc.window_expired;
        return BOARD_EXPIRED;
    }
    view->part[0] = &s_ring[spans.offset[0]];
    view->part[1] = &s_ring[spans.offset[1]];
    view->length[0] = spans.length[0];
    view->length[1] = spans.length[1];
    view->first = first;
    view->trigger_tick = snapshot->run_start_ticks + first + 1U;
    view->segment = snapshot->segment;
    return BOARD_OK;
}

board_result_t AdcStream_ValidateView(const adc_stream_view_t *view, const adc_stream_snapshot_t *snapshot)
{
    driver_spans_t spans;
    adc_stream_snapshot_t current;
    board_result_t status;
    if ((view == NULL) || (snapshot == NULL))
        return BOARD_INVALID;
    if (!AdcStream_IsRunning())
        return BOARD_NOT_READY;
    if (s_adc_private.irq_error != 0U)
        return BOARD_ERROR;
    if ((snapshot->segment != s_adc_private.segment) || (view->segment != s_adc_private.segment))
        return BOARD_EXPIRED;
    status = AdcStream_GetSnapshot(&current);
    if (status != BOARD_OK)
        return status;
    if (!DriverLogic_Window(current.written, current.first_valid, view->first,
                            view->length[0] + view->length[1], BOARD_ADC_RING_SIZE, BOARD_ADC_READ_GUARD,
                            &spans)) {
        ++s_adc.window_expired;
        return BOARD_EXPIRED;
    }
    return BOARD_OK;
}

bool AdcStream_ViewStillValid(const adc_stream_view_t *view, const adc_stream_snapshot_t *snapshot)
{
    return AdcStream_ValidateView(view, snapshot) == BOARD_OK;
}

static void AdcStream_Consume(void)
{
    adc_stream_snapshot_t before;
    adc_stream_snapshot_t after;
    adc_stream_view_t view;
    uint32_t count, part, i;
    uint32_t minimum = 4095U, maximum = 0U, sum = 0U, square = 0U;
    uint32_t variance, start;
    board_result_t status = AdcStream_GetSnapshot(&before);
    if (status != BOARD_OK) {
        if (status == BOARD_BUSY)
            ++s_adc.read_retries;
        return;
    }
    if (s_adc_private.consumer < 1U)
        s_adc_private.consumer = 1U;
    if ((s_adc_private.consumer < before.written) &&
        ((before.written - s_adc_private.consumer) > s_adc.backlog_max))
        s_adc.backlog_max = (uint32_t)(before.written - s_adc_private.consumer);
    if ((s_adc_private.consumer < before.written) &&
        ((before.written - s_adc_private.consumer) > (BOARD_ADC_RING_SIZE - BOARD_ADC_READ_GUARD))) {
        uint64_t next = before.written - (BOARD_ADC_RING_SIZE - BOARD_ADC_READ_GUARD);
        s_adc.read_dropped += (uint32_t)(next - s_adc_private.consumer);
        s_adc.read_overwritten += (uint32_t)(next - s_adc_private.consumer);
        s_adc_private.consumer = next;
        s_adc.consumer_pos = (uint32_t)s_adc_private.consumer;
    }
    if (s_adc_private.consumer >= before.written)
        return;
    count = (uint32_t)(before.written - s_adc_private.consumer);
    if (count > BOARD_ADC_SLICE_SIZE)
        count = BOARD_ADC_SLICE_SIZE;
    status = AdcStream_GetView(&before, s_adc_private.consumer, count, &view);
    if (status != BOARD_OK) {
        if (status == BOARD_BUSY)
            ++s_adc.read_retries;
        return;
    }
    start = DWT->CYCCNT;
    for (part = 0U; part < 2U; ++part) {
        for (i = 0U; i < view.length[part]; ++i) {
            uint32_t value = view.part[part][i];
            if (value > 4095U) {
                ++s_adc.clock_errors;
                AdcStream_Fault(ADC_FAULT_SAMPLE_RANGE);
                return;
            }
            sum += value;
            square += value * value;
            if (value < minimum)
                minimum = value;
            if (value > maximum)
                maximum = value;
        }
    }
    status = AdcStream_GetSnapshot(&after);
    if (status != BOARD_OK) {
        if (status == BOARD_BUSY)
            ++s_adc.read_retries;
        return;
    }
    status = AdcStream_ValidateView(&view, &after);
    if (status != BOARD_OK) {
        /* CNT 正常变化/级联进位也会使快照 BUSY；保留游标并在下一圈重读。
         * 只有窗口确实覆盖时才允许计数丢弃，不能把竞争误报为 DMA drop。 */
        if (status == BOARD_BUSY) {
            ++s_adc.read_retries;
        } else if (status == BOARD_EXPIRED) {
            s_adc.read_dropped += count;
            s_adc.read_overwritten += count;
            s_adc_private.consumer += count;
            s_adc.consumer_pos = (uint32_t)s_adc_private.consumer;
        }
        return;
    }
    /* 快轮询常常每次只有 1 点，累计至少 256 点后再发布有意义的噪声统计。 */
    if (s_adc_private.observer != NULL) {
        const driver_sample_stats_t stats = {.first = view.first,
                                             .sum_sq = square,
                                             .segment = view.segment,
                                             .count = count,
                                             .sum = sum,
                                             .minimum = minimum,
                                             .maximum = maximum};
        s_adc_private.observer(&stats, s_adc_private.observer_context);
    }
    s_adc_private.stats_count += count;
    s_adc_private.stats_sum += sum;
    s_adc_private.stats_square += square;
    if (minimum < s_adc_private.stats_min)
        s_adc_private.stats_min = minimum;
    if (maximum > s_adc_private.stats_max)
        s_adc_private.stats_max = maximum;
    if (s_adc_private.stats_count >= 256U) {
        variance = (uint32_t)((s_adc_private.stats_square * s_adc_private.stats_count -
                               (uint64_t)s_adc_private.stats_sum * s_adc_private.stats_sum) /
                              ((uint64_t)s_adc_private.stats_count * s_adc_private.stats_count));
        s_adc.last_count = s_adc_private.stats_count;
        s_adc.last_min = s_adc_private.stats_min;
        s_adc.last_max = s_adc_private.stats_max;
        s_adc.last_mean = s_adc_private.stats_sum / s_adc_private.stats_count;
        s_adc.last_diff_uv = (int32_t)(((int64_t)s_adc.last_mean - (int64_t)BOARD_ADC_ZERO_CODE) *
                                      s_power.vdda_mv * 1000 / 2048);
        s_adc.last_rms = DriverLogic_Isqrt(variance);
        s_adc_private.stats_count = 0U;
        s_adc_private.stats_sum = 0U;
        s_adc_private.stats_square = 0U;
        s_adc_private.stats_min = 4095U;
        s_adc_private.stats_max = 0U;
    }
    s_adc.samples += count;
    s_adc_private.consumer += count;
    s_adc.consumer_pos = (uint32_t)s_adc_private.consumer;
    count = (DWT->CYCCNT - start) / (BOARD_CORE_HZ / 1000000UL);
    if (count > s_adc.slice_max_us)
        s_adc.slice_max_us = count;
}

static void AdcStream_Run(void)
{
    s_adc.startup_stage = ADC_START_DMA;
    s_adc.config_faults = Board_CheckConfiguration();
    if ((s_adc.config_faults & BOARD_CONFIG_ACQUISITION) != 0U) {
        AdcStream_Fault(ADC_FAULT_DRIVER);
        return;
    }
    SampleClock_Prepare();
    s_adc_private.cursor = (driver_cursor_t){0};
    s_adc_private.consumer = 1U;
    s_adc.dma_written = 0U;
    s_adc.consumer_pos = 1U;
    s_adc_private.stats_count = 0U;
    s_adc_private.stats_sum = 0U;
    s_adc_private.stats_square = 0U;
    s_adc_private.stats_min = 4095U;
    s_adc_private.stats_max = 0U;
    ++s_adc_private.segment;
    s_adc.segment = s_adc_private.segment;
    ++s_adc.first_invalid;
    s_adc_private.run_start_ticks = SampleClock_CachedTicks();
    s_adc_private.irq_error = 0U;
    hadc1.State = HAL_ADC_STATE_READY;
    hadc1.ErrorCode = HAL_ADC_ERROR_NONE;
    hadc1.Lock = HAL_UNLOCKED;
    hdma_adc1.State = HAL_DMA_STATE_READY;
    hdma_adc1.Lock = HAL_UNLOCKED;
    /* ADEN/ADRDY 已由前面的阶段完成，HAL 此处不会等待建立。 */
    if (HAL_ADC_Start_DMA(&hadc1, (uint32_t *)(uintptr_t)s_ring, BOARD_ADC_RING_SIZE) != HAL_OK) {
        AdcStream_Fault(ADC_FAULT_DRIVER);
        return;
    }
    s_adc_private.previous_poll_ms = HAL_GetTick();
    s_adc_private.progress_ms = s_adc_private.previous_poll_ms;
    s_adc_private.previous_poll_cycles = DWT->CYCCNT;
    s_adc_private.state = ADC_STREAM_RUNNING;
    s_adc.startup_stage = ADC_START_RUNNING;
    s_adc_private.job = ADC_JOB_NONE;
    SampleClock_Start();
    if (s_adc_private.diagnostic_active)
        AdcStream_FinishDiagnostic();
}

static void AdcStream_AfterDisable(void)
{
    hdma_adc1.State = HAL_DMA_STATE_READY;
    hdma_adc1.Lock = HAL_UNLOCKED;
    switch (s_adc_private.action) {
    case ADC_ACTION_CALIBRATE:
        AdcStream_PowerCore();
        break;
    case ADC_ACTION_DIAGNOSTIC:
        if (!AdcStream_Configure(true)) {
            AdcStream_Fault(ADC_FAULT_DRIVER);
            break;
        }
        s_adc_private.state = ADC_STREAM_MAINTENANCE;
        s_adc_private.diagnostic_index = 0U;
        s_adc_private.job = ADC_JOB_DIAG_CONFIG;
        break;
    case ADC_ACTION_STREAM:
        if (!AdcStream_Configure(false)) {
            AdcStream_Fault(ADC_FAULT_DRIVER);
            break;
        }
        s_adc_private.ready_action = ADC_READY_STREAM;
        s_adc_private.job = ADC_JOB_ENABLE;
        break;
    case ADC_ACTION_RESTORE:
        s_adc_private.job = ADC_JOB_RESTORE;
        break;
    default:
        s_adc_private.state = ADC_STREAM_STOPPED;
        s_adc_private.job = ADC_JOB_NONE;
        break;
    }
}
static void AdcStream_DiagnosticFailed(void)
{
    s_adc_private.diagnostic.pending_mask |= 1UL << s_adc_private.diagnostic_index;
    s_adc_private.restore_failed = true;
    AdcStream_RequestStop(ADC_ACTION_RESTORE);
}
static void AdcStream_StartGroup(void)
{
    uint32_t now = HAL_GetTick(), cycles = DWT->CYCCNT;
    bool gap = !s_adc_private.conversion_seen || ((now - s_adc_private.last_conversion_ms) >= 2U) ||
               ((cycles - s_adc_private.last_conversion_cycles) > BOARD_CORE_HZ / 1000UL);
    s_adc_private.diagnostic_discard = s_adc_private.diagnostic_first || gap;
    s_adc_private.diagnostic_first = false;
    s_adc_private.conversion_seen = true;
    s_adc_private.last_conversion_cycles = cycles;
    s_adc_private.last_conversion_ms = now;
    ADC1->ISR = ADC_ISR_EOC | ADC_ISR_EOS | ADC_ISR_OVR;
    SET_BIT(ADC1->CR, ADC_CR_ADSTART);
    s_adc_private.job = ADC_JOB_DIAG_WAIT;
    AdcStream_Deadline();
}
void AdcStream_Service(void)
{
    if (!s_adc_private.observations_valid || (HAL_GetTick() != s_adc_private.observe_ms))
        AdcStream_ObserveOpamp();
    if (!PowerMonitor_CanUseAdc() && s_adc_private.have_template &&
        (s_adc_private.state != ADC_STREAM_FAULT)) {
        s_adc_private.calibration_valid = false;
        s_adc_private.needs_reset = true;
        AdcStream_Fault(ADC_FAULT_POWER);
        return;
    }
    if (s_adc_private.irq_error != 0U) {
        uint32_t saved = Board_IrqSave(), errors = s_adc_private.irq_error;
        s_adc_private.irq_error = 0U;
        Board_IrqRestore(saved);
        if ((errors & HAL_ADC_ERROR_OVR) != 0U)
            ++s_adc.overruns;
        if ((errors & HAL_ADC_ERROR_DMA) != 0U)
            ++s_adc.dma_errors;
        AdcStream_Fault(ADC_FAULT_IRQ);
        return;
    }
    if (s_adc_private.state == ADC_STREAM_RUNNING) {
        AdcStream_Consume();
        return;
    }
    switch (s_adc_private.job) {
    case ADC_JOB_REGULATOR:
        if (AdcStream_CycleReady()) {
            if (!AdcStream_Configure(false)) {
                AdcStream_Fault(ADC_FAULT_DRIVER);
                break;
            }
            s_adc_private.job = ADC_JOB_CAL_START;
            s_adc.startup_stage = ADC_START_CALIBRATION;
        } else if (AdcStream_JobExpired())
            AdcStream_Fault(ADC_FAULT_DRIVER);
        break;
    case ADC_JOB_CAL_START:
        if ((ADC1->CR & (ADC_CR_ADEN | ADC_CR_ADSTART | ADC_CR_ADCAL)) != 0U) {
            AdcStream_Fault(ADC_FAULT_DRIVER);
            break;
        }
        MODIFY_REG(ADC1->CR, ADC_CR_ADCALDIF,
                   s_adc_private.calibrating_differential ? ADC_CR_ADCALDIF : 0U);
        SET_BIT(ADC1->CR, ADC_CR_ADCAL);
        s_adc_private.job = ADC_JOB_CAL_WAIT;
        AdcStream_Deadline();
        break;
    case ADC_JOB_CAL_WAIT:
        if ((ADC1->CR & ADC_CR_ADCAL) == 0U) {
            ++s_adc.calibrations;
            s_adc.calibration_factor = ADC1->CALFACT;
            if (s_adc_private.calibrating_differential) {
                ++s_adc.calibrations_differential;
                s_adc.calibration_factor_differential =
                    (ADC1->CALFACT & ADC_CALFACT_CALFACT_D) >> ADC_CALFACT_CALFACT_D_Pos;
                s_adc_private.calibration_valid = true;
            } else {
                ++s_adc.calibrations_single;
                s_adc.calibration_factor_single = ADC1->CALFACT & ADC_CALFACT_CALFACT_S;
            }
            s_adc_private.job = ADC_JOB_CAL_GUARD;
            AdcStream_CycleGuard(1U);
        } else if (AdcStream_JobExpired()) {
            s_adc_private.needs_reset = true;
            AdcStream_Fault(ADC_FAULT_DRIVER);
        }
        break;
    case ADC_JOB_CAL_GUARD:
        if (AdcStream_CycleReady()) {
            if (!s_adc_private.calibrating_differential) {
                s_adc_private.calibrating_differential = true;
                s_adc_private.job = ADC_JOB_CAL_START;
            } else {
                s_adc_private.ready_action = ADC_READY_CORE;
                s_adc_private.job = ADC_JOB_ENABLE;
            }
        } else if (AdcStream_JobExpired())
            AdcStream_Fault(ADC_FAULT_DRIVER);
        break;
    case ADC_JOB_ENABLE:
        s_adc.startup_stage = ADC_START_ENABLE;
        ADC1->ISR = ADC_ISR_ADRDY;
        SET_BIT(ADC1->CR, ADC_CR_ADEN);
        s_adc_private.job = ADC_JOB_READY;
        AdcStream_Deadline();
        break;
    case ADC_JOB_READY:
        if ((ADC1->ISR & ADC_ISR_ADRDY) != 0U) {
            if (s_adc_private.ready_action == ADC_READY_STREAM)
                AdcStream_Run();
            else if (s_adc_private.ready_action == ADC_READY_DIAGNOSTIC)
                AdcStream_StartGroup();
            else {
                s_adc_private.state = ADC_STREAM_STOPPED;
                s_adc_private.job = ADC_JOB_NONE;
                (void)AdcStream_IsCoreReady();
            }
        } else if (AdcStream_JobExpired())
            AdcStream_Fault(ADC_FAULT_DRIVER);
        break;
    case ADC_JOB_STOP_WAIT:
        if ((ADC1->CR & (ADC_CR_ADSTART | ADC_CR_ADSTP | ADC_CR_ADCAL)) == 0U) {
            CLEAR_BIT(ADC1->CFGR, ADC_CFGR_DMAEN);
            AdcStream_DisableDma();
            if ((ADC1->CR & ADC_CR_ADEN) != 0U)
                SET_BIT(ADC1->CR, ADC_CR_ADDIS);
            s_adc_private.job = ADC_JOB_DISABLE_WAIT;
            AdcStream_Deadline();
        } else if (AdcStream_JobExpired()) {
            s_adc_private.needs_reset = true;
            AdcStream_Fault(ADC_FAULT_DRIVER);
        }
        break;
    case ADC_JOB_DISABLE_WAIT:
        if ((ADC1->CR & (ADC_CR_ADEN | ADC_CR_ADDIS)) == 0U)
            AdcStream_AfterDisable();
        else if (AdcStream_JobExpired()) {
            s_adc_private.needs_reset = true;
            AdcStream_Fault(ADC_FAULT_DRIVER);
        }
        break;
    case ADC_JOB_DIAG_CONFIG: {
        static const uint32_t channels[5] = {ADC_CHANNEL_5, ADC_CHANNEL_6, ADC_CHANNEL_8,
                                             ADC_CHANNEL_VREFINT, BOARD_ADC_STREAM_CHANNEL};
        while ((s_adc_private.diagnostic_index < 5U) &&
               ((s_adc_private.diagnostic.channel_mask & (1UL << s_adc_private.diagnostic_index)) == 0U))
            ++s_adc_private.diagnostic_index;
        if (s_adc_private.diagnostic_index == 5U) {
            s_adc_private.job = ADC_JOB_RESTORE;
            break;
        }
        s_adc.startup_stage = ADC_START_DIAGNOSTIC;
        if (AdcStream_Channel(channels[s_adc_private.diagnostic_index], true,
                              s_adc_private.diagnostic_index == 4U) != BOARD_OK) {
            AdcStream_DiagnosticFailed();
            break;
        }
        s_adc_private.diagnostic_count = s_adc_private.diagnostic_sum = 0U;
        s_adc_private.diagnostic.minimum[s_adc_private.diagnostic_index] = 4095U;
        s_adc_private.diagnostic_first = true;
        s_adc_private.job = ADC_JOB_DIAG_PATH;
        AdcStream_CycleGuard(20U);
        break;
    }
    case ADC_JOB_DIAG_PATH:
        if (AdcStream_CycleReady()) {
            s_adc_private.ready_action = ADC_READY_DIAGNOSTIC;
            s_adc_private.job = ADC_JOB_ENABLE;
        } else if (AdcStream_JobExpired())
            AdcStream_DiagnosticFailed();
        break;
    case ADC_JOB_DIAG_WAIT:
        if (((ADC1->ISR & ADC_ISR_EOC) != 0U) && ((ADC1->CR & ADC_CR_ADSTART) == 0U)) {
            uint32_t value = ADC1->DR, index = s_adc_private.diagnostic_index;
            ++s_adc.diagnostic_groups;
            if (value > 4095U) {
                AdcStream_DiagnosticFailed();
                break;
            }
            if (s_adc_private.diagnostic_discard)
                ++s_adc.diagnostic_discarded;
            else {
                s_adc_private.diagnostic_sum += value;
                ++s_adc_private.diagnostic_count;
                if (value < s_adc_private.diagnostic.minimum[index])
                    s_adc_private.diagnostic.minimum[index] = value;
                if (value > s_adc_private.diagnostic.maximum[index])
                    s_adc_private.diagnostic.maximum[index] = value;
            }
            if (s_adc_private.diagnostic_count >= BOARD_ADC_DIAG_POINTS) {
                s_adc_private.diagnostic.sample[index] =
                    (s_adc_private.diagnostic_sum + BOARD_ADC_DIAG_POINTS / 2U) / BOARD_ADC_DIAG_POINTS;
                s_adc_private.diagnostic.completed_mask |= 1UL << index;
                SET_BIT(ADC1->CR, ADC_CR_ADDIS);
                s_adc_private.job = ADC_JOB_DIAG_DISABLE;
                AdcStream_Deadline();
            } else
                AdcStream_StartGroup();
        } else if (AdcStream_JobExpired())
            AdcStream_DiagnosticFailed();
        break;
    case ADC_JOB_DIAG_DISABLE:
        if ((ADC1->CR & (ADC_CR_ADEN | ADC_CR_ADDIS)) == 0U) {
            ++s_adc_private.diagnostic_index;
            s_adc_private.job = ADC_JOB_DIAG_CONFIG;
        } else if (AdcStream_JobExpired())
            AdcStream_DiagnosticFailed();
        break;
    case ADC_JOB_RESTORE:
        s_adc.startup_stage = ADC_START_RESTORE;
        if (!AdcStream_Configure(false)) {
            AdcStream_Fault(ADC_FAULT_DRIVER);
            break;
        }
        if (s_adc_private.opamp_started) {
            s_adc_private.frontend_ready = false;
            s_adc_private.frontend_deadline_cycles =
                DWT->CYCCNT + BOARD_ANALOG_SETTLE_US * (BOARD_CORE_HZ / 1000000UL);
        }
        if (s_adc_private.diagnostic_resume) {
            if (!PowerMonitor_IsQualified() || (SampleClock_ProbeRequest() != BOARD_OK)) {
                AdcStream_Fault(ADC_FAULT_DRIVER);
                break;
            }
            s_adc_private.job = ADC_JOB_CLOCK_WAIT;
            s_adc.startup_stage = ADC_START_CLOCK;
        } else {
            s_adc_private.state = ADC_STREAM_STOPPED;
            s_adc_private.job = ADC_JOB_NONE;
            AdcStream_FinishDiagnostic();
        }
        break;
    case ADC_JOB_CLOCK_WAIT: {
        board_result_t probe = SampleClock_ProbePoll();
        if ((probe == BOARD_OK) && AdcStream_FrontendReady()) {
            s_adc_private.ready_action = ADC_READY_STREAM;
            s_adc_private.job = ADC_JOB_ENABLE;
        } else if (probe == BOARD_ERROR) {
            ++s_adc.clock_errors;
            AdcStream_Fault(ADC_FAULT_DRIVER);
        }
        break;
    }
    default:
        break;
    }
}
board_result_t AdcStream_DiagnosticRequest(uint32_t mask)
{
    if ((mask == 0U) || ((mask & ~ADC_DIAGNOSTIC_ALL) != 0U))
        return BOARD_INVALID;
    if (s_adc_private.diagnostic_active || s_adc_private.diagnostic_ready ||
        ((s_adc_private.state != ADC_STREAM_RUNNING) &&
         ((s_adc_private.state != ADC_STREAM_STOPPED) || (s_adc_private.job != ADC_JOB_NONE))))
        return BOARD_BUSY;
    if (!AdcStream_IsCoreReady())
        return BOARD_NOT_READY;
    if (((mask & (7U | ADC_DIAGNOSTIC_DIFF5)) != 0U) && !AdcStream_FrontendReady())
        return BOARD_NOT_READY;
    s_adc_private.diagnostic = (adc_diagnostic_t){.channel_mask = mask, .result = BOARD_BUSY};
    s_adc_private.diagnostic_active = true;
    s_adc_private.diagnostic_resume = s_adc_private.state == ADC_STREAM_RUNNING;
    s_adc_private.restore_failed = false;
    AdcStream_RequestStop(ADC_ACTION_DIAGNOSTIC);
    return BOARD_OK;
}
board_result_t AdcStream_DiagnosticPoll(adc_diagnostic_t *result)
{
    if (result == NULL)
        return BOARD_INVALID;
    if (!s_adc_private.diagnostic_ready)
        return BOARD_BUSY;
    *result = s_adc_private.diagnostic;
    s_adc_private.diagnostic_ready = false;
    return BOARD_OK;
}
board_result_t AdcStream_CancelDiagnostic(void)
{
    if (!s_adc_private.diagnostic_active)
        return BOARD_OK;
    s_adc_private.diagnostic.result = BOARD_EXPIRED;
    s_adc_private.diagnostic_resume = false;
    AdcStream_RequestStop(ADC_ACTION_RESTORE);
    return BOARD_OK;
}

bool AdcStream_IsRunning(void)
{
    return s_adc_private.state == ADC_STREAM_RUNNING;
}
adc_stream_state_t AdcStream_State(void)
{
    return s_adc_private.state;
}

void HAL_ADC_ConvHalfCpltCallback(ADC_HandleTypeDef *adc)
{
    /* 累计边界事件；名字保留兼容Ozone Watch，不表示未消费或丢样。 */
    if (adc->Instance == ADC1)
        ++s_adc.dma_pending;
}

void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *adc)
{
    if (adc->Instance == ADC1)
        ++s_adc.dma_pending;
}

void HAL_ADC_ErrorCallback(ADC_HandleTypeDef *adc)
{
    if (adc->Instance == ADC1) {
        uint32_t saved = Board_IrqSave();
        s_adc_private.irq_error |= adc->ErrorCode;
        Board_IrqRestore(saved);
    }
}
