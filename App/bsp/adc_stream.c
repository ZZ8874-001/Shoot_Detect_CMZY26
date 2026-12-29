#include "adc_stream.h"
#include "driver_logic.h"
#include "emitter_pwm.h"
#include "pulse_out.h"
#include "sample_clock.h"

typedef enum {
    ADC_JOB_NONE = 0, ADC_JOB_SETTLE, ADC_JOB_CAL_START, ADC_JOB_CAL_WAIT,
    ADC_JOB_CAL_GUARD, ADC_JOB_ENABLE, ADC_JOB_READY, ADC_JOB_STOP_WAIT,
    ADC_JOB_DISABLE_WAIT, ADC_JOB_DIAG_CONFIG, ADC_JOB_DIAG_READY,
    ADC_JOB_DIAG_WAIT, ADC_JOB_DIAG_STOP, ADC_JOB_RESTORE
} adc_job_t;

static volatile uint16_t s_ring[BOARD_ADC_RING_SIZE]
    __attribute__((section(".adc_dma"), aligned(4), used));
typedef struct {
    adc_stream_state_t state;
    adc_job_t job;
    driver_cursor_t cursor;
    uint64_t consumer;
    uint64_t run_start_ticks;
    uint32_t job_deadline_ms;
    uint32_t job_deadline_cycles;
    uint32_t previous_poll_cycles;
    uint32_t previous_poll_ms;
    uint32_t progress_ms;
    uint32_t segment;
    uint32_t diagnostic_index;
    bool diagnostic_discard;
    bool diagnostic_active;
    bool diagnostic_ready;
    bool diagnostic_restore_only;
    bool restore_failed;
    bool restart;
    bool opamp_started;
    adc_diagnostic_t diagnostic;
    volatile uint32_t irq_error;
    uint32_t stats_count;
    uint32_t stats_sum;
    uint64_t stats_square;
    uint32_t stats_min;
    uint32_t stats_max;
} adc_stream_private_t;
static adc_stream_private_t s_adc_private = {.stats_min = 4095U};

volatile adc_stream_metrics_t s_adc = {.last_min = 4095U};

_Static_assert(sizeof(s_ring) == 16384U, "ADC ring must remain 16 KiB");
_Static_assert(BOARD_ADC_RING_SIZE > BOARD_ADC_READ_GUARD + BOARD_ADC_SLICE_SIZE,
               "ADC history is too small");

static bool AdcStream_JobExpired(void)
{
    return Board_DeadlineReached(HAL_GetTick(), s_adc_private.job_deadline_ms);
}

static void AdcStream_Deadline(void)
{
    s_adc_private.job_deadline_ms = HAL_GetTick() + BOARD_ADC_TIMEOUT_MS;
}

static void AdcStream_Fault(void)
{
    SampleClock_Stop();
    PulseOut_CancelAll();
    EmitterPwm_Disable();
    ADC1->IER = 0U;
    CLEAR_BIT(ADC1->CFGR, ADC_CFGR_DMAEN);
    __HAL_DMA_DISABLE(&hdma_adc1);
    s_adc_private.state = ADC_STREAM_FAULT;
    s_adc_private.job = ADC_JOB_NONE;
    if (s_adc_private.diagnostic_active) {
        s_adc_private.diagnostic.result = BOARD_ERROR;
        s_adc_private.diagnostic_ready = true;
        s_adc_private.diagnostic_active = false;
    }
}

static board_result_t AdcStream_Channel(uint32_t channel)
{
    ADC_ChannelConfTypeDef config = {0};
    config.Channel = channel;
    config.Rank = ADC_REGULAR_RANK_1;
    config.SamplingTime = (channel == ADC_CHANNEL_8) ? ADC_SAMPLETIME_12CYCLES_5 :
                                                         ADC_SAMPLETIME_47CYCLES_5;
    config.SingleDiff = ADC_SINGLE_ENDED;
    config.OffsetNumber = ADC_OFFSET_NONE;
    return (HAL_ADC_ConfigChannel(&hadc1, &config) == HAL_OK) ? BOARD_OK : BOARD_ERROR;
}

static void AdcStream_AnalogPins(bool diagnostics)
{
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin = ADC_IR_RX_NN_Pin | ADC_IR_RX_NP_Pin;
    gpio.Mode = diagnostics ? GPIO_MODE_ANALOG_ADC_CONTROL : GPIO_MODE_ANALOG;
    gpio.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &gpio);
}

static void AdcStream_BeginCalibration(void)
{
    s_adc_private.state = ADC_STREAM_CALIBRATING;
    s_adc_private.job = ADC_JOB_CAL_START;
    AdcStream_Deadline();
}

board_result_t AdcStream_Start(void)
{
    if ((s_adc_private.state != ADC_STREAM_STOPPED) || (s_adc_private.job != ADC_JOB_NONE)) return BOARD_BUSY;
    s_adc.config_faults = Board_CheckConfiguration();
    if (s_adc.config_faults != 0U) {
        AdcStream_Fault();
        return BOARD_INVALID;
    }
    if (!s_adc_private.opamp_started) {
        if (HAL_OPAMP_Start(&hopamp1) != HAL_OK) {
            AdcStream_Fault();
            return BOARD_ERROR;
        }
        s_adc_private.opamp_started = true;
    }
    s_adc_private.restore_failed = false;
    s_adc_private.state = ADC_STREAM_CALIBRATING;
    s_adc_private.job = ADC_JOB_SETTLE;
    s_adc_private.job_deadline_cycles = DWT->CYCCNT + BOARD_CORE_HZ / 10000UL;
    return BOARD_OK;
}

static void AdcStream_RequestStop(void)
{
    SampleClock_Stop();
    PulseOut_CancelAll();
    EmitterPwm_Disable();
    ADC1->IER = 0U;
    if ((ADC1->CR & ADC_CR_ADSTART) != 0U) SET_BIT(ADC1->CR, ADC_CR_ADSTP);
    s_adc_private.state = ADC_STREAM_STOP_PENDING;
    s_adc_private.job = ADC_JOB_STOP_WAIT;
    AdcStream_Deadline();
}

static void AdcStream_DiagnosticFailed(void)
{
    s_adc_private.diagnostic.pending_mask |= 1UL << s_adc_private.diagnostic_index;
    s_adc_private.restore_failed = true;
    s_adc_private.diagnostic_restore_only = true;
    s_adc_private.restart = true;
    AdcStream_RequestStop();
}

board_result_t AdcStream_Stop(void)
{
    if (s_adc_private.state == ADC_STREAM_STOPPED) return BOARD_OK;
    if (s_adc_private.state != ADC_STREAM_RUNNING) return BOARD_BUSY;
    s_adc_private.restart = false;
    AdcStream_RequestStop();
    return BOARD_OK;
}

board_result_t AdcStream_Recover(void)
{
    if (s_adc_private.state != ADC_STREAM_FAULT) return BOARD_BUSY;
    s_adc_private.diagnostic_active = false;
    s_adc_private.restart = true;
    s_adc_private.restore_failed = false;
    AdcStream_RequestStop();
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
    if ((snapshot == NULL) || (s_adc_private.state != ADC_STREAM_RUNNING)) return BOARD_NOT_READY;
    result = SampleClock_Capture(&ticks, &hdma_adc1.Instance->CNDTR, &remaining);
    if (result != BOARD_OK) {
        if (result == BOARD_BUSY) ++s_adc.snapshot_busy;
        /* 若外部时钟恰停在级联保护边界，不能永久以“快照忙”掩盖停钟。 */
        if ((now_ms - s_adc_private.progress_ms) >= BOARD_CLOCK_STALL_MS) {
            ++s_adc.clock_errors;
            AdcStream_Fault();
            return BOARD_ERROR;
        }
        return result;
    }
    interval_us = (now_cycles - s_adc_private.previous_poll_cycles) / (BOARD_CORE_HZ / 1000000UL);
    if (interval_us > s_adc.poll_max_us) s_adc.poll_max_us = interval_us;
    /* ms 看门狗同时覆盖 CYCCNT 的 53.7 秒回绕和整圈丢失。 */
    if (((now_ms - s_adc_private.previous_poll_ms) >= 81U) || (remaining > BOARD_ADC_RING_SIZE)) {
        ++s_adc.clock_errors;
        AdcStream_Fault();
        return BOARD_ERROR;
    }
    previous = s_adc_private.cursor.written;
    triggers = ticks - s_adc_private.run_start_ticks;
    if (!DriverLogic_Advance(&s_adc_private.cursor,
            (BOARD_ADC_RING_SIZE - remaining) % BOARD_ADC_RING_SIZE,
            triggers, BOARD_ADC_RING_SIZE)) {
        ++s_adc.clock_errors;
        AdcStream_Fault();
        return BOARD_ERROR;
    }
    if (s_adc_private.cursor.written != previous) s_adc_private.progress_ms = now_ms;
    if ((now_ms - s_adc_private.progress_ms) >= BOARD_CLOCK_STALL_MS) {
        ++s_adc.clock_errors;
        AdcStream_Fault();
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

board_result_t AdcStream_GetView(const adc_stream_snapshot_t *snapshot,
    uint64_t first, uint32_t count, adc_stream_view_t *view)
{
    driver_spans_t spans;
    adc_stream_snapshot_t current;
    board_result_t status;
    if ((snapshot == NULL) || (view == NULL) || !AdcStream_IsRunning() ||
        (snapshot->segment != s_adc_private.segment)) return BOARD_INVALID;
    status = AdcStream_GetSnapshot(&current);
    if (status != BOARD_OK) return status;
    if (!DriverLogic_Window(snapshot->written, snapshot->first_valid, first,
            count, BOARD_ADC_RING_SIZE, BOARD_ADC_READ_GUARD, &spans) ||
        !DriverLogic_Window(current.written, current.first_valid, first,
            count, BOARD_ADC_RING_SIZE, BOARD_ADC_READ_GUARD, &spans)) {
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

board_result_t AdcStream_ValidateView(const adc_stream_view_t *view,
    const adc_stream_snapshot_t *snapshot)
{
    driver_spans_t spans;
    adc_stream_snapshot_t current;
    board_result_t status;
    if ((view == NULL) || (snapshot == NULL)) return BOARD_INVALID;
    if (!AdcStream_IsRunning()) return BOARD_NOT_READY;
    if (s_adc_private.irq_error != 0U) return BOARD_ERROR;
    if ((snapshot->segment != s_adc_private.segment) || (view->segment != s_adc_private.segment)) return BOARD_EXPIRED;
    status = AdcStream_GetSnapshot(&current);
    if (status != BOARD_OK) return status;
    if (!DriverLogic_Window(current.written, current.first_valid,
        view->first, view->length[0] + view->length[1],
        BOARD_ADC_RING_SIZE, BOARD_ADC_READ_GUARD, &spans)) {
        ++s_adc.window_expired;
        return BOARD_EXPIRED;
    }
    return BOARD_OK;
}

bool AdcStream_ViewStillValid(const adc_stream_view_t *view,
    const adc_stream_snapshot_t *snapshot)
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
        if (status == BOARD_BUSY) ++s_adc.read_retries;
        return;
    }
    if (s_adc_private.consumer < 1U) s_adc_private.consumer = 1U;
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
    if (s_adc_private.consumer >= before.written) return;
    count = (uint32_t)(before.written - s_adc_private.consumer);
    if (count > BOARD_ADC_SLICE_SIZE) count = BOARD_ADC_SLICE_SIZE;
    status = AdcStream_GetView(&before, s_adc_private.consumer, count, &view);
    if (status != BOARD_OK) {
        if (status == BOARD_BUSY) ++s_adc.read_retries;
        return;
    }
    start = DWT->CYCCNT;
    for (part = 0U; part < 2U; ++part) {
        for (i = 0U; i < view.length[part]; ++i) {
            uint32_t value = view.part[part][i];
            if (value > 4095U) {
                ++s_adc.clock_errors;
                AdcStream_Fault();
                return;
            }
            sum += value;
            square += value * value;
            if (value < minimum) minimum = value;
            if (value > maximum) maximum = value;
        }
    }
    status = AdcStream_GetSnapshot(&after);
    if (status != BOARD_OK) {
        if (status == BOARD_BUSY) ++s_adc.read_retries;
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
    s_adc_private.stats_count += count;
    s_adc_private.stats_sum += sum;
    s_adc_private.stats_square += square;
    if (minimum < s_adc_private.stats_min) s_adc_private.stats_min = minimum;
    if (maximum > s_adc_private.stats_max) s_adc_private.stats_max = maximum;
    if (s_adc_private.stats_count >= 256U) {
        variance = (uint32_t)((s_adc_private.stats_square * s_adc_private.stats_count -
            (uint64_t)s_adc_private.stats_sum * s_adc_private.stats_sum) /
            ((uint64_t)s_adc_private.stats_count * s_adc_private.stats_count));
        s_adc.last_count = s_adc_private.stats_count;
        s_adc.last_min = s_adc_private.stats_min;
        s_adc.last_max = s_adc_private.stats_max;
        s_adc.last_mean = s_adc_private.stats_sum / s_adc_private.stats_count;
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
    if (count > s_adc.slice_max_us) s_adc.slice_max_us = count;
}

static void AdcStream_Run(void)
{
    s_adc.config_faults = Board_CheckConfiguration();
    if (s_adc.config_faults != 0U) {
        AdcStream_Fault();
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
    if (HAL_ADC_Start_DMA(&hadc1, (uint32_t *)(uintptr_t)s_ring,
                           BOARD_ADC_RING_SIZE) != HAL_OK) {
        AdcStream_Fault();
        return;
    }
    s_adc_private.previous_poll_ms = HAL_GetTick();
    s_adc_private.progress_ms = s_adc_private.previous_poll_ms;
    s_adc_private.previous_poll_cycles = DWT->CYCCNT;
    s_adc_private.state = ADC_STREAM_RUNNING;
    s_adc_private.job = ADC_JOB_NONE;
    SampleClock_Start();
    if (s_adc_private.diagnostic_active) {
        s_adc_private.diagnostic.segment = s_adc_private.segment;
        s_adc_private.diagnostic.result = s_adc_private.restore_failed ? BOARD_ERROR : BOARD_OK;
        s_adc_private.diagnostic_ready = true;
        s_adc_private.diagnostic_active = false;
    }
}

static void AdcStream_Restore(void)
{
    AdcStream_AnalogPins(false);
    hadc1.Init.ExternalTrigConv = ADC_EXTERNALTRIG_T2_TRGO;
    hadc1.Init.DMAContinuousRequests = ENABLE;
    hadc1.State = HAL_ADC_STATE_READY;
    if ((HAL_ADC_Init(&hadc1) != HAL_OK) ||
        (AdcStream_Channel(ADC_CHANNEL_8) != BOARD_OK)) {
        AdcStream_Fault();
        return;
    }
    AdcStream_BeginCalibration();
}

static void AdcStream_DiagNext(void)
{
    static const uint32_t channels[3] = {ADC_CHANNEL_5, ADC_CHANNEL_6, ADC_CHANNEL_8};
    while ((s_adc_private.diagnostic_index < 3U) && ((s_adc_private.diagnostic.channel_mask & (1UL << s_adc_private.diagnostic_index)) == 0U))
        ++s_adc_private.diagnostic_index;
    if (s_adc_private.diagnostic_index == 3U) {
        s_adc_private.job = ADC_JOB_RESTORE;
        return;
    }
    if (AdcStream_Channel(channels[s_adc_private.diagnostic_index]) != BOARD_OK) {
        s_adc_private.diagnostic.pending_mask |= 1UL << s_adc_private.diagnostic_index;
        s_adc_private.restore_failed = true;
        ++s_adc_private.diagnostic_index;
        return;
    }
    ADC1->ISR = ADC_ISR_ADRDY | ADC_ISR_EOC | ADC_ISR_EOS | ADC_ISR_OVR;
    SET_BIT(ADC1->CR, ADC_CR_ADEN);
    s_adc_private.job = ADC_JOB_DIAG_READY;
    s_adc_private.diagnostic_discard = true;
    AdcStream_Deadline();
}

void AdcStream_Service(void)
{
    if (s_adc_private.irq_error != 0U) {
        uint32_t saved = Board_IrqSave();
        uint32_t errors = s_adc_private.irq_error;
        s_adc_private.irq_error = 0U;
        Board_IrqRestore(saved);
        if ((errors & HAL_ADC_ERROR_OVR) != 0U) ++s_adc.overruns;
        if ((errors & HAL_ADC_ERROR_DMA) != 0U) ++s_adc.dma_errors;
        AdcStream_Fault();
        return;
    }
    if (s_adc_private.state == ADC_STREAM_RUNNING) {
        AdcStream_Consume();
        return;
    }
    switch (s_adc_private.job) {
    case ADC_JOB_SETTLE:
        if ((int32_t)(DWT->CYCCNT - s_adc_private.job_deadline_cycles) >= 0)
            AdcStream_BeginCalibration();
        break;
    case ADC_JOB_CAL_START:
        if ((ADC1->CR & (ADC_CR_ADEN | ADC_CR_ADSTART | ADC_CR_ADCAL)) != 0U) {
            AdcStream_Fault();
            break;
        }
        CLEAR_BIT(ADC1->CR, ADC_CR_ADCALDIF);
        SET_BIT(ADC1->CR, ADC_CR_ADCAL);
        s_adc_private.job = ADC_JOB_CAL_WAIT;
        AdcStream_Deadline();
        break;
    case ADC_JOB_CAL_WAIT:
        if ((ADC1->CR & ADC_CR_ADCAL) == 0U) {
            s_adc_private.job_deadline_cycles = DWT->CYCCNT + BOARD_CORE_HZ / 1000000UL;
            s_adc_private.job = ADC_JOB_CAL_GUARD;
        } else if (AdcStream_JobExpired()) AdcStream_Fault();
        break;
    case ADC_JOB_CAL_GUARD:
        if ((int32_t)(DWT->CYCCNT - s_adc_private.job_deadline_cycles) >= 0) s_adc_private.job = ADC_JOB_ENABLE;
        break;
    case ADC_JOB_ENABLE:
        ADC1->ISR = ADC_ISR_ADRDY;
        SET_BIT(ADC1->CR, ADC_CR_ADEN);
        s_adc_private.job = ADC_JOB_READY;
        AdcStream_Deadline();
        break;
    case ADC_JOB_READY:
        if ((ADC1->ISR & ADC_ISR_ADRDY) != 0U) AdcStream_Run();
        else if (AdcStream_JobExpired()) AdcStream_Fault();
        break;
    case ADC_JOB_STOP_WAIT:
        if ((ADC1->CR & (ADC_CR_ADSTART | ADC_CR_ADSTP)) == 0U) {
            CLEAR_BIT(ADC1->CFGR, ADC_CFGR_DMAEN);
            __HAL_DMA_DISABLE(&hdma_adc1);
            if ((ADC1->CR & ADC_CR_ADEN) != 0U) SET_BIT(ADC1->CR, ADC_CR_ADDIS);
            s_adc_private.job = ADC_JOB_DISABLE_WAIT;
            AdcStream_Deadline();
        } else if (AdcStream_JobExpired()) AdcStream_Fault();
        break;
    case ADC_JOB_DISABLE_WAIT:
        if ((ADC1->CR & ADC_CR_ADEN) == 0U) {
            hdma_adc1.State = HAL_DMA_STATE_READY;
            hdma_adc1.Lock = HAL_UNLOCKED;
            hadc1.State = HAL_ADC_STATE_READY;
            if (s_adc_private.diagnostic_active && !s_adc_private.diagnostic_restore_only) {
                AdcStream_AnalogPins(true);
                hadc1.Init.ExternalTrigConv = ADC_SOFTWARE_START;
                hadc1.Init.DMAContinuousRequests = DISABLE;
                if (HAL_ADC_Init(&hadc1) != HAL_OK) {
                    s_adc_private.restore_failed = true;
                    s_adc_private.job = ADC_JOB_RESTORE;
                    break;
                }
                s_adc_private.state = ADC_STREAM_MAINTENANCE;
                s_adc_private.diagnostic_index = 0U;
                s_adc_private.job = ADC_JOB_DIAG_CONFIG;
            } else if (s_adc_private.restart) {
                s_adc_private.restart = false;
                s_adc_private.job = ADC_JOB_RESTORE;
            } else {
                s_adc_private.state = ADC_STREAM_STOPPED;
                s_adc_private.job = ADC_JOB_NONE;
            }
        } else if (AdcStream_JobExpired()) AdcStream_Fault();
        break;
    case ADC_JOB_DIAG_CONFIG:
        AdcStream_DiagNext();
        break;
    case ADC_JOB_DIAG_READY:
        if ((ADC1->ISR & ADC_ISR_ADRDY) != 0U) {
            ADC1->ISR = ADC_ISR_EOC | ADC_ISR_EOS | ADC_ISR_OVR;
            SET_BIT(ADC1->CR, ADC_CR_ADSTART);
            s_adc_private.job = ADC_JOB_DIAG_WAIT;
            AdcStream_Deadline();
        } else if (AdcStream_JobExpired()) AdcStream_DiagnosticFailed();
        break;
    case ADC_JOB_DIAG_WAIT:
        if (((ADC1->ISR & ADC_ISR_EOC) != 0U) && ((ADC1->CR & ADC_CR_ADSTART) == 0U)) {
            uint32_t value = ADC1->DR;
            ADC1->ISR = ADC_ISR_EOS | ADC_ISR_OVR;
            if (s_adc_private.diagnostic_discard) {
                s_adc_private.diagnostic_discard = false;
                SET_BIT(ADC1->CR, ADC_CR_ADSTART);
                AdcStream_Deadline();
            } else {
                s_adc_private.diagnostic.sample[s_adc_private.diagnostic_index] = value;
                s_adc_private.job = ADC_JOB_DIAG_STOP;
                AdcStream_Deadline();
            }
        } else if (AdcStream_JobExpired()) {
            AdcStream_DiagnosticFailed();
        }
        break;
    case ADC_JOB_DIAG_STOP:
        if ((ADC1->CR & ADC_CR_ADEN) == 0U) {
            ++s_adc_private.diagnostic_index;
            s_adc_private.job = ADC_JOB_DIAG_CONFIG;
        } else if (AdcStream_JobExpired()) AdcStream_DiagnosticFailed();
        else if ((ADC1->CR & (ADC_CR_ADSTART | ADC_CR_ADDIS)) == 0U)
            SET_BIT(ADC1->CR, ADC_CR_ADDIS);
        break;
    case ADC_JOB_RESTORE:
        AdcStream_Restore();
        break;
    default:
        break;
    }
}

board_result_t AdcStream_DiagnosticRequest(uint32_t channel_mask)
{
    if ((channel_mask == 0U) || ((channel_mask & ~7UL) != 0U)) return BOARD_INVALID;
    if ((s_adc_private.state != ADC_STREAM_RUNNING) || s_adc_private.diagnostic_active || s_adc_private.diagnostic_ready) return BOARD_BUSY;
    s_adc_private.diagnostic = (adc_diagnostic_t){0};
    s_adc_private.diagnostic.channel_mask = channel_mask;
    s_adc_private.diagnostic.result = BOARD_BUSY;
    s_adc_private.diagnostic_active = true;
    s_adc_private.diagnostic_restore_only = false;
    s_adc_private.restore_failed = false;
    s_adc_private.restart = false;
    AdcStream_RequestStop();
    return BOARD_OK;
}

board_result_t AdcStream_DiagnosticPoll(adc_diagnostic_t *result)
{
    if (result == NULL) return BOARD_INVALID;
    if (!s_adc_private.diagnostic_ready) return BOARD_BUSY;
    *result = s_adc_private.diagnostic;
    s_adc_private.diagnostic_ready = false;
    return BOARD_OK;
}

bool AdcStream_IsRunning(void) { return s_adc_private.state == ADC_STREAM_RUNNING; }
adc_stream_state_t AdcStream_State(void) { return s_adc_private.state; }

void HAL_ADC_ConvHalfCpltCallback(ADC_HandleTypeDef *adc)
{
    /* 累计边界事件；名字保留兼容Ozone Watch，不表示未消费或丢样。 */
    if (adc->Instance == ADC1) ++s_adc.dma_pending;
}

void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *adc)
{
    if (adc->Instance == ADC1) ++s_adc.dma_pending;
}

void HAL_ADC_ErrorCallback(ADC_HandleTypeDef *adc)
{
    if (adc->Instance == ADC1) {
        uint32_t saved = Board_IrqSave();
        s_adc_private.irq_error |= adc->ErrorCode;
        Board_IrqRestore(saved);
    }
}
