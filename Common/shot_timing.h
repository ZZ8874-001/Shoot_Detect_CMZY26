#ifndef SHOT_TIMING_H
#define SHOT_TIMING_H

#include <stdbool.h>
#include <stdint.h>

/* Shared wire contract; no HAL dependencies. Source time unit: 10 us / 256. */
#define SHOT_WIRE_VERSION 2U
#define SHOT_FRAME_BASE 0x523U
#define SHOT_FRAME_COUNT 5U
#define SHOT_PROBE_ID 0x520U
#define SHOT_PROBE_OPCODE 0x20U
/* 新增速度帧 0x528（不占用预留 0x522），标准帧 DLC8 大端：
 * byte0-1 同一事件 sequence，byte2-5 epoch，byte6-7 u16 mm/s（0xFFFF 无效，
 * 合法 1000..40000 对应 1..40 m/s）；仅对正式确认事件在其五帧之后发送。 */
#define SHOT_SPEED_FRAME_ID 0x528U
#define SHOT_SPEED_DLC 8U
#define SHOT_SPEED_SEQUENCE_OFFSET 0U
#define SHOT_SPEED_EPOCH_OFFSET 2U
#define SHOT_SPEED_VALUE_OFFSET 6U
#define SHOT_SPEED_INVALID 0xFFFFU
#define SHOT_SPEED_MIN_MM_S 1000U
#define SHOT_SPEED_MAX_MM_S 40000U
#define SHOT_HISTORY_SIZE 128U
#define SHOT_EDGE_DEPTH 16U
#define SHOT_RX_TIMEOUT_NS 250000000ULL
#define SHOT_REQUEST_TIMEOUT_NS 1000000000ULL
#define SHOT_SYNC_MAX_AGE_NS 2000000000ULL
/* v2 帧布局（标准帧 DLC=8，大端）：头帧 byte0-1 序号、byte2-5 epoch、byte6 版本、
   byte7 flags；其余四帧 byte2-7 依次为 48 位 Q8 tick。 */
#define SHOT_WIRE_DLC 8U
#define SHOT_WIRE_BYTE_BITS 8U
#define SHOT_Q8_SHIFT 8U
#define SHOT_TIME_FIELDS 4U
#define SHOT_OUTPUT_TIME_BASE 2U          /* time_q8[] 中中心输出预约的起点索引 */
#define SHOT_WIRE_SEQUENCE_OFFSET 0U
#define SHOT_WIRE_SEQUENCE_BYTES 2U
#define SHOT_WIRE_EPOCH_OFFSET 2U
#define SHOT_WIRE_EPOCH_BYTES 4U
#define SHOT_WIRE_VERSION_OFFSET 6U
#define SHOT_WIRE_FLAGS_OFFSET 7U
#define SHOT_WIRE_PAYLOAD_OFFSET 2U
#define SHOT_WIRE_TIME_BYTES 6U
#define SHOT_WIRE_FLAGS_MASK 0x1FU
/* 维护探测请求（0x520）：byte0 版本、byte1 操作码、byte2-3 序号、byte4-7 epoch。 */
#define SHOT_PROBE_VERSION_OFFSET 0U
#define SHOT_PROBE_OPCODE_OFFSET 1U
#define SHOT_PROBE_SEQUENCE_OFFSET 2U
#define SHOT_PROBE_EPOCH_OFFSET 4U
/* 输出预约相对估计值最多提前 5000 tick（50 ms），与检测侧预约上限一致。 */
#define SHOT_MAX_OUTPUT_LEAD_TICKS 5000U
#define SHOT_MAX_OUTPUT_LEAD_Q8 ((uint64_t)SHOT_MAX_OUTPUT_LEAD_TICKS << SHOT_Q8_SHIFT)
#define SHOT_CHANNELS 2U
#define SHOT_FIRST_SEQUENCE 1U
#define SHOT_SEQUENCE_HALF_RANGE 0x8000U
/* 时基映射参数（工程筛选初值，需按台架波形校准）。 */
#define SHOT_ANCHOR_MIN_SPACING_NS 20000000ULL
#define SHOT_ANCHOR_REBASE_NS 1000000000ULL
#define SHOT_LOCK_ANCHORS 4U
#define SHOT_RESIDUAL_MIN_SAMPLES 2U
#define SHOT_RATE_MIN_SCALE 0.998          /* ±2000 ppm 初值 */
#define SHOT_RATE_MAX_SCALE 1.002

enum {
    SHOT_CENTER_VALID = 1U,
    SHOT_EXIT_VALID = 2U,
    SHOT_CENTER_OUTPUT = 4U,
    SHOT_EXIT_OUTPUT = 8U,
    SHOT_CALIBRATION = 16U
};
enum {
    SHOT_LOG_MAPPED = 1U,
    SHOT_LOG_CENTER_GPIO = 2U,
    SHOT_LOG_EXIT_GPIO = 4U,
    SHOT_LOG_CROSSCHECK_OK = 8U,
    SHOT_LOG_FIRST = 16U,
    SHOT_LOG_DELAY_VALID = 32U,
    SHOT_LOG_AMBIGUOUS = 64U,
    SHOT_LOG_UNSYNCED = 128U,
    /* 已认领待校验的首发候选被显式取消；迟到边沿不得复活结果。 */
    SHOT_LOG_CANCELLED = 256U,
    /* 记录已无后续可判定工作（匹配窗关闭/无待判窗口），服务不再修改。 */
    SHOT_LOG_SETTLED = 512U
};
/* 首发请求生命周期：等待首条可归属记录 -> 已认领待校验 -> 结案（有效/无效/超时）。 */
typedef enum {
    SHOT_REQUEST_IDLE = 0,
    SHOT_REQUEST_WAITING = 1,
    SHOT_REQUEST_CLAIMED = 2
} shot_request_state_t;

typedef struct {
    uint32_t epoch;
    uint16_t sequence;
    uint16_t flags;
    /* Center estimate, exit estimate, center output target, exit output target. */
    uint64_t time_q8[SHOT_TIME_FIELDS];
} shot_event_t;
typedef struct {
    uint16_t id;
    uint8_t data[SHOT_WIRE_DLC];
} shot_wire_frame_t;

bool ShotWire_Encode(const shot_event_t *event, uint32_t part, shot_wire_frame_t *frame);
typedef struct {
    shot_event_t event;
    uint64_t started_ns;
    uint8_t mask;
    uint32_t rejected, incomplete;
} shot_decoder_t;
bool ShotWire_Decode(shot_decoder_t *decoder, uint16_t id, uint8_t dlc,
                     const uint8_t data[SHOT_WIRE_DLC], uint64_t now_ns, shot_event_t *event);
bool ShotSpeed_Encode(uint16_t sequence, uint32_t epoch, uint16_t speed_mm_s,
                      shot_wire_frame_t *frame);
bool ShotSpeed_Decode(uint16_t id, uint8_t dlc, const uint8_t data[SHOT_SPEED_DLC],
                      uint16_t *sequence, uint32_t *epoch, uint16_t *speed_mm_s);

typedef struct {
    uint32_t epoch, samples;
    uint64_t detector_anchor_q8, host_anchor_ns, updated_ns;
    double ns_per_q8;
    int64_t last_residual_ns;
    uint64_t residual_peak_ns;
    bool initialized, locked;
} shot_clock_map_t;
/* Only feed independently identified calibration pairs. Never pair by FIFO alone. */
bool ShotClock_AddAnchor(shot_clock_map_t *map, uint32_t epoch,
                         uint64_t detector_q8, uint64_t host_ns,
                         uint64_t tolerance_ns);
bool ShotClock_Map(const shot_clock_map_t *map, uint32_t epoch, uint64_t detector_q8,
                    uint64_t now_ns, uint64_t *host_ns);

typedef struct {
    shot_event_t event;
    uint64_t archive_number, received_ns, center_host_ns;
    uint64_t gpio_ns[SHOT_CHANNELS];
    int64_t gpio_residual_ns[SHOT_CHANNELS];
    uint64_t request_ns;
    uint32_t request_id, status;
    int64_t first_delay_ns;
    /* 0x528 速度帧单独关联；缺失（speed_seen=0）或 0xFFFF 仅使速度无效。 */
    uint16_t speed_mm_s;
    uint8_t speed_seen;
    uint8_t speed_valid;
} shot_record_t;
typedef struct {
    uint64_t time_ns;
    bool used;
} shot_edge_t;
typedef struct {
    shot_clock_map_t clock;
    shot_record_t records[SHOT_HISTORY_SIZE];
    shot_edge_t edges[SHOT_CHANNELS][SHOT_EDGE_DEPTH];
    uint32_t edge_write[SHOT_CHANNELS];
    uint64_t written, overwritten;
    uint32_t duplicates, sequence_gaps, epoch_changes, edge_overruns;
    uint32_t request_timeouts, overlapping_requests, cancelled_requests;
    uint32_t request_id;
    uint64_t request_ns;
    uint64_t last_first_record; /* archive number, zero means no result */
    bool request_pending, have_event;
    uint32_t last_epoch;
    uint16_t last_sequence;
    /* H2: 显式会话与请求生命周期。session_epoch=0 时沿用旧式隐式 epoch 切换。 */
    uint32_t session_epoch;
    uint8_t request_state;
    uint8_t request_claimed;
    uint64_t claimed_record;
    uint32_t stale_events;
    uint32_t cancelled_claimed;
    uint32_t speed_matched, speed_unmatched, speed_duplicates;
} shot_recorder_t;

void ShotRecorder_Init(shot_recorder_t *recorder);
bool ShotRecorder_Request(shot_recorder_t *recorder, uint32_t request_id, uint64_t host_ns);
void ShotRecorder_CancelRequest(shot_recorder_t *recorder);
void ShotRecorder_Edge(shot_recorder_t *recorder, uint32_t channel, uint64_t host_ns);
/* Called from one service context; all complete events are archived, including unsynced ones. */
bool ShotRecorder_Event(shot_recorder_t *recorder, const shot_event_t *event, uint64_t received_ns);
/* 显式切换会话 epoch：清理旧匹配/边沿/序号基线并取消未决请求，保留环形历史。
   绑定后其它 epoch 的完整事件按 stale_events 拒绝，新会话第一条事件不再重置映射。 */
bool ShotRecorder_SetEpoch(shot_recorder_t *recorder, uint32_t epoch);
/* 关联 0x528 速度帧到最近的同 epoch+sequence 完整记录。 */
bool ShotRecorder_Speed(shot_recorder_t *recorder, uint32_t epoch, uint16_t sequence,
                        uint16_t speed_mm_s);
void ShotRecorder_Service(shot_recorder_t *recorder, uint64_t now_ns, uint64_t tolerance_ns);
bool ShotRecorder_Read(const shot_recorder_t *recorder, uint64_t number, shot_record_t *record);

#endif
