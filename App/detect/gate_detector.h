#ifndef APP_GATE_DETECTOR_H
#define APP_GATE_DETECTOR_H

#include <stdbool.h>
#include <stdint.h>
#include "gate_profile.h"

/* HAL 无关的流式单光门检测内核（P1）。
 * 输入为已验证的原始 ADC 切片；Service 通过应用注入的历史读取适配器按小块
 * （每轮 ≤64 个历史样本或一个局部阶段）复核候选，不复制整段波形。
 * 候选按原始样本中心索引登记；未闭合区间/迟到峰由 watermark 阻断，
 * 不越过仍开放的较早越限区间发布结论。 */

#define GATE_TASK_DEPTH 3U
#define GATE_PENDING_PEAKS 8U
#define GATE_HISTORY_CHUNK 64U
#define GATE_WARMUP_POINTS 64U

typedef enum {
    GATE_HIST_OK = 0,
    GATE_HIST_BUSY,
    GATE_HIST_EXPIRED
} gate_history_status_t;

/* 应用适配器：读取全局索引 first_index 起的连续原始码（0..4095）。
 * BUSY 不推进游标；EXPIRED 表示段变化/丢样/快照失效，附带 got 可为部分样本。 */
typedef gate_history_status_t (*gate_history_read_t)(void *context, uint64_t first_index,
                                                     uint16_t count, uint16_t *raw_out,
                                                     uint16_t *got);
typedef struct {
    gate_history_read_t read;
    void *context;
} gate_history_t;

typedef enum {
    GATE_CLASS_REJECTED = 0,
    GATE_CLASS_CONFIRMED = 1,
    GATE_CLASS_SUSPECT = 2,
    GATE_CLASS_MERGED = 3
} gate_class_t;

typedef enum {
    GATE_REASON_NONE = 0,
    GATE_REASON_INCOMPLETE = 1,
    GATE_REASON_WIDTH_RANGE = 2,
    GATE_REASON_CONTRAST = 3,
    GATE_REASON_INTERIOR = 4,
    GATE_REASON_EDGES = 5,
    GATE_REASON_SHAPE = 6,
    GATE_REASON_RECOVERY = 7,
    GATE_REASON_LONG_DISTURBANCE = 8,
    GATE_REASON_AMBIGUOUS = 9,
    GATE_REASON_HISTORY_EXPIRED = 10,
    GATE_REASON_OVERFLOW = 11,
    GATE_REASON_LEVEL_INVALID = 12
} gate_reason_t;

typedef enum {
    GATE_SPEED_VALID = 0,
    GATE_SPEED_NOT_AUTHORIZED = 1,
    GATE_SPEED_PROVISIONAL = 2,
    GATE_SPEED_WIDTH_DOMAIN = 3,
    GATE_SPEED_DELTA_GE_WIDTH = 4,
    GATE_SPEED_OUT_OF_RANGE = 5,
    GATE_SPEED_PROFILE_INVALID = 6
} gate_speed_reason_t;

enum {
    GATE_RESULT_FLAG_LONG = 1UL << 0,
    GATE_RESULT_FLAG_AMBIGUOUS = 1UL << 1,
    GATE_RESULT_FLAG_TAIL = 1UL << 2,
    GATE_RESULT_FLAG_SENSITIVE = 1UL << 3,
    GATE_RESULT_FLAG_GUARDED = 1UL << 4,
    GATE_RESULT_FLAG_SPEED_CANDIDATE = 1UL << 5,
    GATE_RESULT_FLAG_SPEED_FORMAL = 1UL << 6,
    GATE_RESULT_FLAG_SPEED_PROVISIONAL = 1UL << 7,
    GATE_RESULT_FLAG_SHAPE_PASS = 1UL << 8
};

typedef struct {
    uint32_t algorithm_id;
    uint32_t profile_id;
    uint32_t optical_assembly_id;
    uint32_t segment;
    uint32_t sequence;           /* 本段内匹配事件号，从 1 开始 */
    uint64_t in_q16;             /* 入沿 50% 交点：绝对样本索引 Q16 */
    uint64_t out_q16;            /* 出沿 50% 交点：绝对样本索引 Q16 */
    uint64_t center_q16;         /* (in+out)/2 Q16 */
    int32_t w_q16;               /* 50% 宽度，Q16 采样 */
    int32_t w30_q16;             /* 70%-30% 宽 */
    int32_t w70_q16;             /* 30%-70% 宽 */
    int32_t w357_q16;            /* 30/50/70 平均宽 */
    int32_t entry_dur_q16;       /* 入沿 10-90% 时长，Q16 采样 */
    int32_t exit_dur_q16;        /* 出沿 10-90% 时长，Q16 采样 */
    int32_t amp_in_q16;
    int32_t amp_out_q16;
    int32_t jump_ratio_q16;
    int32_t asymmetry_q16;
    int32_t edge_ratio_q16;
    int32_t fill_q16;
    int32_t drop_q16;
    int32_t pre_to_post_q16;
    int32_t shape_rms_q16;
    int32_t pre_level;
    int32_t top_level;
    int32_t end_level;
    int32_t post_level;
    uint32_t speed_mm_s;
    uint8_t speed_valid;         /* 0/1：域内可计算候选速度 */
    uint8_t speed_reason;        /* gate_speed_reason_t */
    uint8_t classification;      /* gate_class_t */
    uint8_t reason;              /* gate_reason_t */
    uint16_t flags;
    uint8_t tail_ok;
    uint8_t reserved;
} gate_result_t;

typedef struct {
    uint32_t segments, discontinuity_resets, samples, filtered_points, warmups;
    uint32_t candidates, guard_ignored, long_disturbance, merged_peaks;
    uint32_t peak_overflow, task_overflow, task_aborted;
    uint32_t pairs, tasks_created, results_reported;
    uint32_t confirmed, suspect, merged, rejected;
    uint32_t history_busy, history_expired;
    uint32_t peak_pending_max;
    uint32_t last_result_reason;
} gate_detector_diag_t;

void GateDetector_Init(const gate_profile_t *profile, const gate_history_t *history);
void GateDetector_Reset(void);
void GateDetector_SetHistory(const gate_history_t *history);
void GateDetector_SetSegment(uint32_t segment);
bool GateDetector_OnSamples(uint32_t segment, uint64_t first_index,
                            const uint16_t *raw, uint32_t count);
void GateDetector_Service(void);
bool GateDetector_PopResult(gate_result_t *result);
bool GateDetector_HasWork(void);
const gate_detector_diag_t *GateDetector_Diagnostics(void);
uint32_t GateDetector_StateSize(void);

#endif
