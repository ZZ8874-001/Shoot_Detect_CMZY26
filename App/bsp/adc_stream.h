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

extern volatile uint32_t s_adc_config_faults;
extern volatile uint32_t s_adc_samples;
extern volatile uint32_t s_adc_trigger_ticks;
/* 历史名称：半满/全满回调累计次数，不是待处理数或丢样数；100 kS/s时约24.4次/秒。 */
extern volatile uint32_t s_adc_dma_pending;
extern volatile uint32_t s_adc_segment;
extern volatile uint32_t s_adc_overruns;
extern volatile uint32_t s_adc_dma_errors;
extern volatile uint32_t s_adc_clock_errors;
extern volatile uint32_t s_adc_window_expired;
extern volatile uint32_t s_adc_read_dropped;
extern volatile uint32_t s_adc_read_retries;
extern volatile uint32_t s_adc_read_overwritten;
extern volatile uint32_t s_adc_snapshot_busy;
extern volatile uint32_t s_adc_dma_written;
extern volatile uint32_t s_adc_consumer_pos;
extern volatile uint32_t s_adc_backlog_max;
extern volatile uint32_t s_adc_poll_max_us;
extern volatile uint32_t s_adc_slice_max_us;
extern volatile uint32_t s_adc_first_invalid;
extern volatile uint32_t s_adc_last_min;
extern volatile uint32_t s_adc_last_max;
extern volatile uint32_t s_adc_last_mean;
extern volatile uint32_t s_adc_last_rms;
extern volatile uint32_t s_adc_last_count;

#endif
