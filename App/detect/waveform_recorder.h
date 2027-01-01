#ifndef APP_WAVEFORM_RECORDER_H
#define APP_WAVEFORM_RECORDER_H

#include <stdbool.h>
#include <stdint.h>

/* 单发弹丸波形录制核心（无HAL依赖，detect层）。
 * 数据来源是应用从ADC原始切片观察者转发的、已通过AdcStream_ValidateView的样本切片；
 * 本模块不访问外设、CAN或应用状态。算法与窗口定义见 Docs/Waveform_Recording_Plan.md。
 * 所有入口由主循环调用，不在ISR中运行。 */

#define WAVEFORM_SAMPLE_HZ          100000UL
#define WAVEFORM_PRE_POINTS         500U
#define WAVEFORM_POST_MS_MIN        5U
#define WAVEFORM_POST_MS_MAX        60U
#define WAVEFORM_POST_POINTS_PER_MS (WAVEFORM_SAMPLE_HZ / 1000UL)
#define WAVEFORM_POST_POINTS_MAX    (WAVEFORM_POST_MS_MAX * WAVEFORM_POST_POINTS_PER_MS) /* 6000 */
#define WAVEFORM_MAX_POINTS         (WAVEFORM_PRE_POINTS + WAVEFORM_POST_POINTS_MAX)      /* 6500 */
#define WAVEFORM_RING_CAPACITY      WAVEFORM_MAX_POINTS
#define WAVEFORM_WARMUP_POINTS      10000UL
#define WAVEFORM_RMS_HISTORY_MAX    16U
#define WAVEFORM_DC_SHIFT_MIN       8U
#define WAVEFORM_DC_SHIFT_MAX       16U
#define WAVEFORM_RMS_POINTS_MIN     4U
#define WAVEFORM_RMS_POINTS_MAX     16U
#define WAVEFORM_MIN_RMS_MIN        1U
#define WAVEFORM_MIN_RMS_MAX        2048U
#define WAVEFORM_NOISE_MULT_MIN_Q8  256UL   /* 1.0 */
#define WAVEFORM_NOISE_MULT_MAX_Q8  4096UL  /* 16.0 */
#define WAVEFORM_CONFIRM_MIN        1U
#define WAVEFORM_CONFIRM_MAX        16U
#define WAVEFORM_CRC_CHUNK_BYTES    256U    /* 每次Service最多处理的字节数 */

typedef enum {
    WAVEFORM_STATE_IDLE = 0,
    WAVEFORM_STATE_WARMUP,
    WAVEFORM_STATE_ARMED,
    WAVEFORM_STATE_POST,
    WAVEFORM_STATE_FINALIZING,
    WAVEFORM_STATE_READY,
    WAVEFORM_STATE_ABORTED
} waveform_state_t;

typedef enum {
    WAVEFORM_REASON_NONE = 0,
    WAVEFORM_REASON_CANCELLED,
    WAVEFORM_REASON_SEQUENCE,
    WAVEFORM_REASON_SEGMENT,
    WAVEFORM_REASON_STREAM_ERROR,
    WAVEFORM_REASON_GENERATION,
    WAVEFORM_REASON_QUALIFICATION,
    WAVEFORM_REASON_INTERNAL
} waveform_reason_t;

typedef struct {
    uint32_t post_ms;       /* 5..60 整数毫秒 */
    uint32_t dc_shift;      /* 8..16 */
    uint32_t rms_points;    /* 4、8、16 */
    uint32_t min_rms;       /* 1..2048 ADC码 */
    uint32_t noise_mult_q8; /* Q8，1.0..16.0 */
    uint32_t confirm_points; /* 1..16 */
} waveform_config_t;

typedef struct {
    uint64_t window_first;  /* 窗口首点 k-500 的段内样本序号 */
    uint64_t trigger_abs;   /* 首个连续越限样本 k */
    uint64_t first_tick;    /* 窗口首点对应的硬件触发tick（10 us单位） */
    uint32_t points;        /* N = 500 + P */
    uint32_t oldest_offset; /* 冻结环中下一写入位置（最老样本） */
    uint32_t trigger_index; /* 保存数组中的零基触发索引，固定500 */
    uint32_t post_points;   /* P = post_ms * 100 */
    uint32_t crc32;         /* 物理顺序[0,N)半字的小端字节CRC32 */
    uint32_t min_code;
    uint32_t max_code;
    uint32_t dc_q16;        /* 锁定直流 Q16 */
    uint32_t noise_rms_q8;  /* 预热噪声RMS Q8 */
    uint32_t threshold_q8;  /* 触发门限 Q8 */
    waveform_config_t config;
} waveform_descriptor_t;

/* 独立录制环：静态6500半字，逻辑环长为本次配置的N。 */
extern volatile uint16_t g_waveform_ring[WAVEFORM_RING_CAPACITY];

void WaveformRecorder_Init(void);
bool WaveformRecorder_ConfigValid(const waveform_config_t *config);
/* 仅IDLE且配置有效时受理；受理后进入WARMUP。 */
bool WaveformRecorder_Arm(const waveform_config_t *config, uint32_t segment);
/* 只中止WARMUP/ARMED/POST；FINALIZING/READY/ABORTED/IDLE忽略并保留首个原因。 */
void WaveformRecorder_Abort(waveform_reason_t reason);
/* 释放READY或ABORTED回IDLE；其它状态返回false。 */
bool WaveformRecorder_Release(void);
/* 接收一段连续样本切片；只在WARMUP/ARMED/POST期间生效。 */
void WaveformRecorder_AddSamples(uint64_t first, uint32_t segment, uint32_t count,
                                 uint64_t first_trigger_tick, const uint16_t *samples);
/* 每轮至多推进256字节的冻结CRC；其余状态为空操作。 */
void WaveformRecorder_Service(void);
waveform_state_t WaveformRecorder_State(void);
waveform_reason_t WaveformRecorder_Reason(void);
uint32_t WaveformRecorder_ProgressWarmup(void);
uint32_t WaveformRecorder_ProgressPost(void);
uint32_t WaveformRecorder_SampleCount(void);
/* READY时可调用；ABORTED时仅部分字段有意义，调用者须先判断状态。 */
void WaveformRecorder_GetDescriptor(waveform_descriptor_t *result);

#endif
