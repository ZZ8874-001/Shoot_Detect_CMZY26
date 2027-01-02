#ifndef APP_GATE_MARKER_H
#define APP_GATE_MARKER_H

#include "board.h"

/* D2 正常时基按需标记（常亮、检测OFF、连续采样）：
 * 0x520/0x521 大端扩展操作码 0x40..0x45；一次只保留一组在途标记，
 * 不经过 ShotReport 正式事件队列，不消耗正式序号。 */
#define GATE_MARKER_MAX_POINTS 17U /* 0..15 拟合点，16 独立验证点 */
#define GATE_MARKER_TASK_TIMEOUT_MS 5000U
#define GATE_MARKER_CAP_NORMAL_TIMEBASE (1UL << 0)
#define GATE_MARKER_CAP_DUAL_CHANNEL (1UL << 1)
#define GATE_MARKER_CAP_RESULT_SNAPSHOT (1UL << 2)
#define GATE_MARKER_CAP_BIND_EPOCH (1UL << 3)
#define GATE_MARKER_CAPABILITIES (GATE_MARKER_CAP_NORMAL_TIMEBASE | \
    GATE_MARKER_CAP_DUAL_CHANNEL | GATE_MARKER_CAP_RESULT_SNAPSHOT | \
    GATE_MARKER_CAP_BIND_EPOCH)
#define GATE_MARKER_CHANNEL_EXIT (1UL << 0)   /* PA8 / TIM1_CH1 */
#define GATE_MARKER_CHANNEL_CENTER (1UL << 1) /* PA9 / TIM1_CH2，必须预约 */
/* ARM参数: point[7:0] | lead_ticks[23:8] | channel_mask[31:24] */
#define GATE_MARKER_ARM_POINT_MASK 0xFFUL
#define GATE_MARKER_ARM_LEAD_SHIFT 8U
#define GATE_MARKER_ARM_LEAD_MASK 0xFFFFUL
#define GATE_MARKER_ARM_CHANNEL_SHIFT 24U
/* READ参数: point[15:8] | field[7:0] */
#define GATE_MARKER_READ_FIELD_MASK 0xFFUL
#define GATE_MARKER_READ_POINT_SHIFT 8U

typedef enum {
    GATE_MARKER_STATE_IDLE = 0,
    GATE_MARKER_STATE_PREPARED = 1,
    GATE_MARKER_STATE_AWAIT_BIND = 2,
    GATE_MARKER_STATE_BOUND = 3,
    GATE_MARKER_STATE_INVALIDATED = 4
} gate_marker_state_t;

typedef enum {
    GATE_MARKER_OUTCOME_NONE = 0,
    GATE_MARKER_OUTCOME_SCHEDULED = 1,
    GATE_MARKER_OUTCOME_PARTIAL = 2,
    GATE_MARKER_OUTCOME_EXPIRED = 3,
    GATE_MARKER_OUTCOME_CONFLICT = 4,
    GATE_MARKER_OUTCOME_BUSY = 5,
    GATE_MARKER_OUTCOME_FAILED = 6,
    GATE_MARKER_OUTCOME_INVALIDATED = 7
} gate_marker_outcome_t;

typedef enum {
    GATE_MARKER_INVALID_NONE = 0,
    GATE_MARKER_INVALID_CANCELLED,
    GATE_MARKER_INVALID_CONDITION,
    GATE_MARKER_INVALID_SESSION,
    GATE_MARKER_INVALID_TIMEOUT,
    GATE_MARKER_INVALID_GATE_LEAVE
} gate_marker_invalid_t;

typedef enum {
    GATE_MARKER_FIELD_TASK_ID = 0x00,
    GATE_MARKER_FIELD_SOURCE_SEGMENT = 0x01,
    GATE_MARKER_FIELD_CONFIG_GENERATION = 0x02,
    GATE_MARKER_FIELD_CLOCK_GENERATION = 0x03,
    GATE_MARKER_FIELD_STATE = 0x04,
    GATE_MARKER_FIELD_BOUND_EPOCH = 0x05,
    GATE_MARKER_FIELD_START_EPOCH = 0x06,
    GATE_MARKER_FIELD_POINT_COUNT = 0x07,
    GATE_MARKER_FIELD_INVALID_REASON = 0x08,
    GATE_MARKER_FIELD_QUALIFICATION = 0x09, /* bit0供电 bit1时钟 bit2常亮 */
    GATE_MARKER_FIELD_MARKER_SEQ = 0x10,
    GATE_MARKER_FIELD_TARGET_Q8_LOW = 0x11,
    GATE_MARKER_FIELD_TARGET_Q8_HIGH = 0x12,
    GATE_MARKER_FIELD_REQUEST_MASK = 0x13,
    GATE_MARKER_FIELD_SCHEDULED_MASK = 0x14,
    GATE_MARKER_FIELD_OUTCOME = 0x15,
    GATE_MARKER_FIELD_TARGET_TICK_LOW = 0x16,
    GATE_MARKER_FIELD_SCHEDULE_RESULT = 0x17,
    GATE_MARKER_FIELD_ARM_ARGUMENT = 0x18
} gate_marker_field_t;

typedef struct {
    bool qualified;          /* App_GateQualified()：常亮、连续采样、无维护 */
    bool startup_ready;      /* startup_stage == APP_START_READY */
    bool calibration_active; /* 光学校准/保存活动 */
    bool store_pending;
    bool hp_active;
    bool diag_active;
    bool light_on;           /* 发射常亮连续 */
    bool gate_occupying;
    bool detector_has_work;
    uint32_t pending_outputs;
    bool power_qualified, clock_qualified;
    uint32_t mode;           /* gate_mode_t */
    uint32_t gate_epoch;
    uint32_t report_epoch;
    uint32_t segment;
    uint32_t config_generation;
    uint32_t clock_generation;
    uint32_t adc_errors;
} gate_marker_env_t;

typedef struct {
    uint32_t state;          /* gate_marker_state_t */
    uint32_t task_id;
    uint32_t marker_seq;     /* 最近一个已记录标记号 */
    uint32_t point_count;
    uint32_t segment, config_generation, clock_generation, start_epoch;
    uint32_t qualification;
    uint32_t invalid_reason; /* gate_marker_invalid_t */
    uint32_t bound_epoch;
    uint32_t last_point, last_outcome, last_request_mask, last_scheduled_mask;
    uint32_t last_target_tick;
    uint64_t last_target_q8;
    uint32_t prepare_requests, arm_requests, scheduled, partial, expired, conflicts;
    uint32_t busy, arm_failed, duplicate_arms, invalidated, cancels, binds, timeouts;
} gate_marker_metrics_t;
extern volatile gate_marker_metrics_t s_marker;

void GateMarker_Init(void);
void GateMarker_Service(const gate_marker_env_t *env);
board_result_t GateMarker_Control(uint8_t opcode, uint32_t argument, uint32_t *value,
                                  const gate_marker_env_t *env);
bool GateMarker_IsActive(void);
bool GateMarker_BlocksEpochChange(void);
bool GateMarker_BlocksModeChange(uint32_t target_mode);
void GateMarker_OnModeChanged(uint32_t new_mode);
void GateMarker_OnGateLeave(void);

#endif
