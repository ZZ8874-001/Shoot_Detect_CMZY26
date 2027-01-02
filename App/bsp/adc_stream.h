#ifndef APP_ADC_STREAM_H
#define APP_ADC_STREAM_H

#include "board.h"
#include "driver_logic.h"

typedef enum {
    ADC_STREAM_STOPPED = 0,
    ADC_STREAM_CALIBRATING,
    ADC_STREAM_RUNNING,
    ADC_STREAM_STOP_PENDING,
    ADC_STREAM_MAINTENANCE,
    ADC_STREAM_RECOVERING,
    ADC_STREAM_FAULT
} adc_stream_state_t;

typedef enum {
    ADC_START_IDLE = 0,
    ADC_START_FRONTEND,
    ADC_START_CLOCK,
    ADC_START_CALIBRATION,
    ADC_START_ENABLE,
    ADC_START_DMA,
    ADC_START_RUNNING,
    ADC_START_REGULATOR,
    ADC_START_DIAGNOSTIC,
    ADC_START_RESTORE
} adc_startup_stage_t;

typedef enum {
    ADC_FAULT_NONE = 0,
    ADC_FAULT_DRIVER,
    ADC_FAULT_IRQ,
    ADC_FAULT_CLOCK_SNAPSHOT_STALL,
    ADC_FAULT_POLL_INTERVAL,
    ADC_FAULT_DMA_REMAINING,
    ADC_FAULT_PROGRESS_MISMATCH,
    ADC_FAULT_NO_PROGRESS,
    ADC_FAULT_SAMPLE_RANGE,
    ADC_FAULT_POWER
} adc_fault_reason_t;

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

/* adc_diagnostic_t 中 sample[]/minimum[]/maximum[] 的索引，与 ADC_DIAGNOSTIC_* 掩码位一一对应。 */
enum {
    ADC_DIAGNOSTIC_INDEX_CH5 = 0,
    ADC_DIAGNOSTIC_INDEX_CH6,
    ADC_DIAGNOSTIC_INDEX_CH8,
    ADC_DIAGNOSTIC_INDEX_VREFINT,
    ADC_DIAGNOSTIC_INDEX_DIFF5,
    ADC_DIAGNOSTIC_INDEX_COUNT
};

typedef struct {
    uint32_t segment;
    uint32_t channel_mask;
    uint32_t pending_mask;
    uint32_t sample[ADC_DIAGNOSTIC_INDEX_COUNT]; /* 原CH5/CH6/CH8/VREFINT均为单端；追加CH5差分。 */
    uint32_t minimum[ADC_DIAGNOSTIC_INDEX_COUNT];
    uint32_t maximum[ADC_DIAGNOSTIC_INDEX_COUNT];
    uint32_t vdda_mv;
    board_result_t result;
    uint32_t completed_mask;
} adc_diagnostic_t;

#define ADC_DIAGNOSTIC_CH5 1UL
#define ADC_DIAGNOSTIC_CH6 2UL
#define ADC_DIAGNOSTIC_CH8 4UL
#define ADC_DIAGNOSTIC_VREFINT 8UL
#define ADC_DIAGNOSTIC_DIFF5 16UL
#define ADC_DIAGNOSTIC_SINGLE_ENDED 15UL
#define ADC_DIAGNOSTIC_ALL 31UL
/* 前端相关的有引脚通道（不含纯内部 VREFINT/差分对）；CH8 仅保留显式维护诊断。 */
#define ADC_DIAGNOSTIC_FRONTEND_CHANNELS (ADC_DIAGNOSTIC_CH5 | ADC_DIAGNOSTIC_CH6 | ADC_DIAGNOSTIC_CH8)
#define ADC_DIAGNOSTIC_FRONTEND (ADC_DIAGNOSTIC_CH5 | ADC_DIAGNOSTIC_CH6 | \
                                 ADC_DIAGNOSTIC_VREFINT | ADC_DIAGNOSTIC_DIFF5)

typedef void (*adc_stats_observer_t)(const driver_sample_stats_t *stats, void *context);
void AdcStream_SetStatsObserver(adc_stats_observer_t observer, void *context);
/* 原始样本切片观察者：只有快照与AdcStream_ValidateView()均BOARD_OK后同步交付，
 * 仍不复用摘要回调；BUSY不交付、EXPIRED沿用丢样统计。samples指向模块私有64半字
 * 暂存区，只在回调期间有效；first/trigger_tick以当前采样段为单位。 */
typedef void (*adc_samples_observer_t)(uint64_t first, uint32_t segment, uint32_t count,
                                       uint64_t first_trigger_tick, const uint16_t *samples,
                                       void *context);
void AdcStream_SetSamplesObserver(adc_samples_observer_t observer, void *context);
/* Init只初始化/校准ADC内核，不等待OPAMP、外部触发时钟或CAN。 */
board_result_t AdcStream_Init(void);
bool AdcStream_IsCoreReady(void);
board_result_t AdcStream_RequestCalibration(void);
/* Prepare仅启动OPAMP，要求实测VDDA已合格；不启动ADC校准/采样。 */
board_result_t AdcStream_Prepare(void);
bool AdcStream_FrontendReady(void);
board_result_t AdcStream_Start(void);
/* 启动有光静态标定专用：供电合格、ADC停止、发射已开启时保留发射。 */
board_result_t AdcStream_StartIlluminated(void);
board_result_t AdcStream_Stop(void);
board_result_t AdcStream_Recover(void);
board_result_t AdcStream_GetSnapshot(adc_stream_snapshot_t *snapshot);
board_result_t AdcStream_GetView(const adc_stream_snapshot_t *snapshot, uint64_t first, uint32_t count,
                                 adc_stream_view_t *view);
/* BUSY 表示快照竞争，调用者应保留读游标重试；仅 EXPIRED 表示窗口失效。 */
board_result_t AdcStream_ValidateView(const adc_stream_view_t *view, const adc_stream_snapshot_t *snapshot);
/* 兼容查询：false 包括 BUSY，不能据此推进游标或累计丢样。 */
bool AdcStream_ViewStillValid(const adc_stream_view_t *view, const adc_stream_snapshot_t *snapshot);
bool AdcStream_IsRunning(void);
bool AdcStream_IsQuiescent(void);
adc_stream_state_t AdcStream_State(void);
void AdcStream_Service(void);
board_result_t AdcStream_DiagnosticRequest(uint32_t channel_mask);
board_result_t AdcStream_DiagnosticRequestIlluminated(uint32_t channel_mask);
board_result_t AdcStream_DiagnosticPoll(adc_diagnostic_t *result);
board_result_t AdcStream_CancelDiagnostic(void);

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
    uint32_t startup_stage;
    uint32_t failure_stage;
    uint32_t core_ready;
    uint32_t calibrations;
    uint32_t calibration_factor;
    uint32_t resets;
    uint32_t diagnostic_groups;
    uint32_t diagnostic_discarded;
    uint32_t calibrations_single, calibrations_differential;
    uint32_t calibration_factor_single, calibration_factor_differential;
    int32_t last_diff_uv;
    uint32_t fault_reason, fault_ms, fault_segment;
    uint32_t last_mean_q16; /* 与last_diff_uv同窗的完整均值；除65536得到ADC码。last_mean保留旧整数口径。 */
} adc_stream_metrics_t;

extern volatile adc_stream_metrics_t s_adc;

#endif
