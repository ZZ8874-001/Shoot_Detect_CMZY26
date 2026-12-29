#ifndef APP_ADC_STREAM_H
#define APP_ADC_STREAM_H

#include "board.h"

typedef enum {
    ADC_STREAM_STOPPED = 0,
    ADC_STREAM_CALIBRATING,
    ADC_STREAM_RUNNING,
    ADC_STREAM_STOP_PENDING,
    ADC_STREAM_MAINTENANCE,
    ADC_STREAM_RECOVERING,
    ADC_STREAM_FAULT
} adc_stream_state_t;

typedef struct {
    uint32_t segment;
    uint64_t written;
    uint64_t first_valid;
    uint64_t trigger_ticks;
    uint64_t run_start_ticks;
    uint32_t head;
    uint32_t remaining;
    uint32_t errors;
} adc_stream_snapshot_t;

typedef struct {
    const volatile uint16_t *part[2];
    uint32_t length[2];
    uint64_t first;
    uint64_t trigger_tick;
    uint32_t segment;
} adc_stream_view_t;

typedef struct {
    uint32_t segment;
    uint32_t channel_mask;
    uint32_t pending_mask;
    uint32_t sample[3];
    board_result_t result;
} adc_diagnostic_t;

#define ADC_DIAGNOSTIC_CH5 1UL
#define ADC_DIAGNOSTIC_CH6 2UL
#define ADC_DIAGNOSTIC_CH8 4UL

board_result_t AdcStream_Start(void);
board_result_t AdcStream_Stop(void);
board_result_t AdcStream_Recover(void);
board_result_t AdcStream_GetSnapshot(adc_stream_snapshot_t *snapshot);
board_result_t AdcStream_GetView(const adc_stream_snapshot_t *snapshot,
    uint64_t first, uint32_t count, adc_stream_view_t *view);
/* BUSY 表示快照竞争，调用者应保留读游标重试；仅 EXPIRED 表示窗口失效。 */
board_result_t AdcStream_ValidateView(const adc_stream_view_t *view,
    const adc_stream_snapshot_t *snapshot);
/* 兼容查询：false 包括 BUSY，不能据此推进游标或累计丢样。 */
bool AdcStream_ViewStillValid(const adc_stream_view_t *view,
    const adc_stream_snapshot_t *snapshot);
bool AdcStream_IsRunning(void);
adc_stream_state_t AdcStream_State(void);
void AdcStream_Service(void);
board_result_t AdcStream_DiagnosticRequest(uint32_t channel_mask);
board_result_t AdcStream_DiagnosticPoll(adc_diagnostic_t *result);

typedef struct {
    uint32_t config_faults;
    uint32_t samples;
    uint32_t trigger_ticks;
    /* 半满/全满回调累计数，不是待处理数或丢样数。 */
    uint32_t dma_pending;
    uint32_t segment;
    uint32_t overruns;
    uint32_t dma_errors;
    uint32_t clock_errors;
    uint32_t window_expired;
    uint32_t read_dropped;
    uint32_t read_retries;
    uint32_t read_overwritten;
    uint32_t snapshot_busy;
    uint32_t dma_written;
    uint32_t consumer_pos;
    uint32_t backlog_max;
    uint32_t poll_max_us;
    uint32_t slice_max_us;
    uint32_t first_invalid;
    uint32_t last_min;
    uint32_t last_max;
    uint32_t last_mean;
    uint32_t last_rms;
    uint32_t last_count;
} adc_stream_metrics_t;

extern volatile adc_stream_metrics_t s_adc;

#endif
