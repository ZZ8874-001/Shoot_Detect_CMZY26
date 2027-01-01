#ifndef APP_RECORDER_CONTROL_H
#define APP_RECORDER_CONTROL_H

#include "waveform_recorder.h"
#include <stddef.h>

/* 录制控制层（App/app）：共享RAM邮箱 s_recorder、配置校验、应用资格、维护互斥、
 * 只读身份与布局描述表。协议定义见 Docs/Waveform_Recording_Plan.md §7。
 * 主循环调用；ISR不访问此协议。 */

#define RECORDER_MAGIC             0x31524357UL /* 小端内存字节为 "WCR1" */
#define RECORDER_ABI               1U
#define RECORDER_LAYOUT_MAGIC      0x31544C52UL /* 小端内存字节为 "RLT1" */
#define RECORDER_LAYOUT_VERSION    1U
#define RECORDER_SHARED_MAX_BYTES  448U
#define RECORDER_FIRMWARE_VERSION_BYTES 28U
#define RECORDER_FIRMWARE_BUILD_BYTES   24U
#define RECORDER_MCU_UID_BYTES     12U
#define RECORDER_REQUEST_RESERVED_BYTES 16U
#define RECORDER_STATUS_RESERVED_BYTES  16U
#define RECORDER_FREEZE_RESERVED_BYTES  32U
#define RECORDER_FIELD_NAME_BYTES  24U

/* 受理结果沿用 BOARD_OK..BOARD_ERROR（0..7）。 */
typedef enum {
    RECORDER_OPCODE_ARM = 1U,
    RECORDER_OPCODE_CANCEL = 2U,
    RECORDER_OPCODE_RELEASE = 3U
} recorder_opcode_t;

typedef enum {
    RECORDER_CANCEL_WAITING = 0U, /* 默认：仅WARMUP/ARMED，POST返回BUSY */
    RECORDER_CANCEL_POST = 1U     /* 显式允许中止POST */
} recorder_cancel_scope_t;

/* 共享字段访问权限。 */
enum {
    REC_ACCESS_IDENTITY = 1U,
    REC_ACCESS_REQUEST = 2U,
    REC_ACCESS_STATUS = 3U,
    REC_ACCESS_FREEZE = 4U
};

/* 当前硬件资格位（s_recorder.qualification）。位定义是布局清单的一部分。 */
enum {
    RECORDER_QUAL_STAGE_READY = 1UL << 0,       /* 阶段18 READY */
    RECORDER_QUAL_STARTUP_COMPLETE = 1UL << 1,  /* 启动完成 */
    RECORDER_QUAL_LIGHT_CAL = 1UL << 2,         /* 有光静态标定有效 */
    RECORDER_QUAL_EMITTER_FULL = 1UL << 3,      /* 发射开启且100%占空比 */
    RECORDER_QUAL_POWER = 1UL << 4,             /* 供电合格 */
    RECORDER_QUAL_FRONTEND = 1UL << 5,          /* 前端就绪 */
    RECORDER_QUAL_CLOCK = 1UL << 6,             /* 外部时钟合格 */
    RECORDER_QUAL_STREAM = 1UL << 7,            /* 采样粗检/启动自检通过 */
    RECORDER_QUAL_ADC_RUNNING = 1UL << 8,       /* 连续ADC运行 */
    RECORDER_QUAL_NO_DIAGNOSTIC = 1UL << 9,     /* 无诊断占用 */
    RECORDER_QUAL_NO_CALIBRATION = 1UL << 10,   /* 无校准进行中 */
    RECORDER_QUAL_NO_FLASH = 1UL << 11,         /* 无Flash维护 */
    RECORDER_QUAL_PULSES_IDLE = 1UL << 12,      /* 无脉冲/待发事件 */
    RECORDER_QUAL_SHOT_IDLE = 1UL << 13,        /* 无待发弹丸上报 */
    RECORDER_QUAL_REQUIRED = (1UL << 14) - 1UL
};

/* 共享结构字段清单：X=u32字段，XA=定长字节数组。
 * 顺序即结构体物理顺序；名称为布局清单与协议CRC字段名。 */
#define RECORDER_SHARED_FIELDS(X, XA) \
    X(magic, REC_ACCESS_IDENTITY) \
    X(abi, REC_ACCESS_IDENTITY) \
    X(struct_size, REC_ACCESS_IDENTITY) \
    X(ring_capacity, REC_ACCESS_IDENTITY) \
    X(ring_address, REC_ACCESS_IDENTITY) \
    XA(firmware_version, RECORDER_FIRMWARE_VERSION_BYTES, REC_ACCESS_IDENTITY) \
    XA(firmware_build, RECORDER_FIRMWARE_BUILD_BYTES, REC_ACCESS_IDENTITY) \
    XA(mcu_uid, RECORDER_MCU_UID_BYTES, REC_ACCESS_IDENTITY) \
    X(command, REC_ACCESS_REQUEST) \
    X(request_seq, REC_ACCESS_REQUEST) \
    X(opcode, REC_ACCESS_REQUEST) \
    X(nonce_lo, REC_ACCESS_REQUEST) \
    X(nonce_hi, REC_ACCESS_REQUEST) \
    X(capture_id, REC_ACCESS_REQUEST) \
    X(post_ms, REC_ACCESS_REQUEST) \
    X(dc_shift, REC_ACCESS_REQUEST) \
    X(rms_points, REC_ACCESS_REQUEST) \
    X(min_rms, REC_ACCESS_REQUEST) \
    X(noise_mult_q8, REC_ACCESS_REQUEST) \
    X(confirm_points, REC_ACCESS_REQUEST) \
    X(cancel_scope, REC_ACCESS_REQUEST) \
    XA(request_reserved, RECORDER_REQUEST_RESERVED_BYTES, REC_ACCESS_REQUEST) \
    X(request_crc, REC_ACCESS_REQUEST) \
    X(ack_seq, REC_ACCESS_STATUS) \
    X(result, REC_ACCESS_STATUS) \
    X(state, REC_ACCESS_STATUS) \
    X(reason, REC_ACCESS_STATUS) \
    X(heartbeat, REC_ACCESS_STATUS) \
    X(current_nonce_lo, REC_ACCESS_STATUS) \
    X(current_nonce_hi, REC_ACCESS_STATUS) \
    X(current_capture_id, REC_ACCESS_STATUS) \
    X(progress_warmup, REC_ACCESS_STATUS) \
    X(progress_post, REC_ACCESS_STATUS) \
    X(qualification, REC_ACCESS_STATUS) \
    X(sample_count, REC_ACCESS_STATUS) \
    XA(status_reserved, RECORDER_STATUS_RESERVED_BYTES, REC_ACCESS_STATUS) \
    X(freeze_publish_seq, REC_ACCESS_FREEZE) \
    X(f_nonce_lo, REC_ACCESS_FREEZE) \
    X(f_nonce_hi, REC_ACCESS_FREEZE) \
    X(f_capture_id, REC_ACCESS_FREEZE) \
    X(f_segment, REC_ACCESS_FREEZE) \
    X(f_window_first_lo, REC_ACCESS_FREEZE) \
    X(f_window_first_hi, REC_ACCESS_FREEZE) \
    X(f_trigger_lo, REC_ACCESS_FREEZE) \
    X(f_trigger_hi, REC_ACCESS_FREEZE) \
    X(f_first_tick_lo, REC_ACCESS_FREEZE) \
    X(f_first_tick_hi, REC_ACCESS_FREEZE) \
    X(f_points, REC_ACCESS_FREEZE) \
    X(f_oldest_offset, REC_ACCESS_FREEZE) \
    X(f_trigger_index, REC_ACCESS_FREEZE) \
    X(f_crc32, REC_ACCESS_FREEZE) \
    X(f_vdda_mv, REC_ACCESS_FREEZE) \
    X(f_reference_mv, REC_ACCESS_FREEZE) \
    X(f_config_generation, REC_ACCESS_FREEZE) \
    X(f_power_generation, REC_ACCESS_FREEZE) \
    X(f_adc_generation, REC_ACCESS_FREEZE) \
    X(f_sample_hz, REC_ACCESS_FREEZE) \
    X(f_channel, REC_ACCESS_FREEZE) \
    X(f_differential, REC_ACCESS_FREEZE) \
    X(f_zero_code, REC_ACCESS_FREEZE) \
    X(f_resolution_bits, REC_ACCESS_FREEZE) \
    X(f_oversampling_ratio, REC_ACCESS_FREEZE) \
    X(f_oversampling_shift, REC_ACCESS_FREEZE) \
    X(f_sample_cycles_x10, REC_ACCESS_FREEZE) \
    X(f_post_ms, REC_ACCESS_FREEZE) \
    X(f_dc_shift, REC_ACCESS_FREEZE) \
    X(f_rms_points, REC_ACCESS_FREEZE) \
    X(f_min_rms, REC_ACCESS_FREEZE) \
    X(f_noise_mult_q8, REC_ACCESS_FREEZE) \
    X(f_confirm_points, REC_ACCESS_FREEZE) \
    X(f_dc_q16, REC_ACCESS_FREEZE) \
    X(f_noise_rms_q8, REC_ACCESS_FREEZE) \
    X(f_threshold_q8, REC_ACCESS_FREEZE) \
    X(f_min_code, REC_ACCESS_FREEZE) \
    X(f_max_code, REC_ACCESS_FREEZE) \
    X(f_overruns, REC_ACCESS_FREEZE) \
    X(f_dma_errors, REC_ACCESS_FREEZE) \
    X(f_clock_errors, REC_ACCESS_FREEZE) \
    X(f_read_dropped, REC_ACCESS_FREEZE) \
    X(f_read_overwritten, REC_ACCESS_FREEZE) \
    XA(freeze_reserved, RECORDER_FREEZE_RESERVED_BYTES, REC_ACCESS_FREEZE)

typedef struct {
#define RECORDER_DECL_FIELD(name, access) uint32_t name;
#define RECORDER_DECL_ARRAY(name, bytes, access) uint8_t name[bytes];
    RECORDER_SHARED_FIELDS(RECORDER_DECL_FIELD, RECORDER_DECL_ARRAY)
#undef RECORDER_DECL_FIELD
#undef RECORDER_DECL_ARRAY
} recorder_shared_t;

#define RECORDER_SUM_FIELD(name, access) + (uint32_t)sizeof(((recorder_shared_t *)0)->name)
#define RECORDER_SUM_ARRAY(name, bytes, access) + (uint32_t)sizeof(((recorder_shared_t *)0)->name)
enum { RECORDER_SHARED_SUM_BYTES = 0 RECORDER_SHARED_FIELDS(RECORDER_SUM_FIELD, RECORDER_SUM_ARRAY) };
#undef RECORDER_SUM_FIELD
#undef RECORDER_SUM_ARRAY

#define RECORDER_COUNT_FIELD(name, access) + 1
#define RECORDER_COUNT_ARRAY(name, bytes, access) + 1
enum { RECORDER_FIELD_COUNT = 0 RECORDER_SHARED_FIELDS(RECORDER_COUNT_FIELD, RECORDER_COUNT_ARRAY) };
#undef RECORDER_COUNT_FIELD
#undef RECORDER_COUNT_ARRAY

_Static_assert(sizeof(recorder_shared_t) <= RECORDER_SHARED_MAX_BYTES,
               "s_recorder shared struct must stay within 448 bytes");
_Static_assert(sizeof(recorder_shared_t) == RECORDER_SHARED_SUM_BYTES,
               "recorder shared struct must not contain implicit padding");
/* 请求CRC覆盖 [request_seq, request_crc) 的规范化字段（含request_reserved），
 * 不含command与request_crc本身；区间必须是4字节整数倍。 */
_Static_assert((offsetof(recorder_shared_t, request_crc) -
                offsetof(recorder_shared_t, request_seq)) == 64U,
               "request CRC range must cover the canonical request fields");
_Static_assert(offsetof(recorder_shared_t, command) + 4U == offsetof(recorder_shared_t, request_seq),
               "command must immediately precede request_seq");
_Static_assert(offsetof(recorder_shared_t, ack_seq) == offsetof(recorder_shared_t, request_crc) + 4U,
               "status group must follow the request CRC");
_Static_assert(offsetof(recorder_shared_t, freeze_publish_seq) ==
                   offsetof(recorder_shared_t, status_reserved) + RECORDER_STATUS_RESERVED_BYTES,
               "freeze group must follow status");

typedef struct {
    char name[RECORDER_FIELD_NAME_BYTES];
    uint32_t offset;
    uint32_t width;
    uint32_t access;
} recorder_field_desc_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t header_bytes;
    uint32_t struct_size;
    uint32_t ring_capacity;
    uint32_t field_count;
    recorder_field_desc_t fields[RECORDER_FIELD_COUNT];
} recorder_layout_desc_t;

/* 只读身份/状态/冻结描述符共享区。主机只在启动时写请求组，固件负责其余字段。 */
extern volatile recorder_shared_t s_recorder;
/* 只读布局描述表：由RecorderControl_Init引用，构建工具从ELF导出recorder_layout.json。 */
extern const recorder_layout_desc_t g_recorder_layout;

/* 主循环提供的实时上下文，避免控制模块直接读取其它驱动内部状态。 */
typedef struct {
    uint32_t now_ms;            /* HAL_GetTick() */
    uint32_t qualification;     /* RECORDER_QUAL_* 位 */
    uint32_t segment;           /* s_adc.segment */
    uint32_t config_generation; /* s_app.config_generation */
    uint32_t power_generation;  /* s_power.generation */
    uint32_t adc_generation;    /* s_adc.calibrations */
    uint32_t overruns;
    uint32_t dma_errors;
    uint32_t clock_errors;
    uint32_t read_dropped;
    uint32_t read_overwritten;
    uint32_t vdda_mv;
    uint32_t reference_mv;
} recorder_context_t;

void RecorderControl_Init(void);
void RecorderControl_Service(const recorder_context_t *context);
/* 录制占用查询：非IDLE（含READY/ABORTED待RELEASE）时为true，
 * 供调试邮箱与CAN维护入口在受理前返回BUSY。 */
bool RecorderControl_IsOccupying(void);
/* 明确停止/关光/真实硬件故障优先：先使未完成录制（WARMUP/ARMED/POST）ABORTED，
 * 再执行原有安全动作；READY/ABORTED/FINALIZING不受影响。 */
void RecorderControl_AbortUnfinished(waveform_reason_t reason);
/* 返回描述表字段数；初始化引用以保留常量表，同时供启动自检核对。 */
uint32_t RecorderControl_LayoutFieldCount(void);

#endif
