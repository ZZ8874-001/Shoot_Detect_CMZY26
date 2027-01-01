#include "recorder_control.h"
#include "main_app.h"

/* 录制控制层实现：共享RAM邮箱、请求握手、资格/代次连续性、冻结描述符发布。
 * 协议与验收要求见 Docs/Waveform_Recording_Plan.md §6-§7。 */

#define RECORDER_CRC32_POLY 0xEDB88320UL
#define RECORDER_CRC32_INIT 0xFFFFFFFFUL

volatile recorder_shared_t s_recorder;
const recorder_layout_desc_t g_recorder_layout = {
    .magic = RECORDER_LAYOUT_MAGIC,
    .version = RECORDER_LAYOUT_VERSION,
    .header_bytes = (uint32_t)offsetof(recorder_layout_desc_t, fields),
    .struct_size = (uint32_t)sizeof(recorder_shared_t),
    .ring_capacity = WAVEFORM_RING_CAPACITY,
    .field_count = RECORDER_FIELD_COUNT,
    .fields = {
#define RECORDER_LAYOUT_ENTRY(field, kind) \
        { .name = #field, \
          .offset = (uint32_t)offsetof(recorder_shared_t, field), \
          .width = (uint32_t)sizeof(((recorder_shared_t *)0)->field), \
          .access = (uint32_t)(kind) },
#define RECORDER_LAYOUT_ARRAY(field, bytes, kind) RECORDER_LAYOUT_ENTRY(field, kind)
        RECORDER_SHARED_FIELDS(RECORDER_LAYOUT_ENTRY, RECORDER_LAYOUT_ARRAY)
#undef RECORDER_LAYOUT_ENTRY
#undef RECORDER_LAYOUT_ARRAY
    }
};

typedef struct {
    uint32_t last_seq;      /* 最近处理的请求序号（也是command提交值） */
    uint32_t last_digest;   /* 最近处理的请求CRC，用于识别完全相同重传 */
    uint32_t last_result;   /* 最近处理的请求结果 */
    uint32_t capture_counter;
    uint32_t current_nonce_lo, current_nonce_hi;
    uint32_t current_capture_id;
    uint32_t arm_segment;
    uint32_t arm_config_generation, arm_power_generation, arm_adc_generation;
    uint32_t arm_overruns, arm_dma_errors, arm_clock_errors, arm_read_dropped, arm_read_overwritten;
    uint32_t arm_vdda_mv, arm_reference_mv;
    uint32_t freeze_published;
    uint32_t pending_ack;
    uint32_t pending_result;
} recorder_control_private_t;
static recorder_control_private_t s_recorder_control_private;

_Static_assert(sizeof(recorder_shared_t) <= RECORDER_SHARED_MAX_BYTES,
               "shared descriptor must stay within the 448 byte budget");

uint32_t __attribute__((noinline)) RecorderControl_LayoutFieldCount(void)
{
    /* 通过volatile取址读取，阻止编译器把引用折叠掉导致常量表被--gc-sections裁剪；
     * 表本身仍在Flash只读区，运行期不写。 */
    const volatile uint32_t *count = &g_recorder_layout.field_count;
    return *count;
}

static uint32_t RecorderControl_Crc32Byte(uint32_t crc, uint8_t byte)
{
    uint32_t i;
    crc ^= (uint32_t)byte;
    for (i = 0U; i < 8U; ++i)
        crc = ((crc & 1U) != 0U) ? ((crc >> 1U) ^ RECORDER_CRC32_POLY) : (crc >> 1U);
    return crc;
}

/* 规范化小端读取：不依赖结构体内部字节解释，主机按字段小端字节序计算同一CRC。 */
static uint32_t RecorderControl_ReadU32(uint32_t offset)
{
    const volatile uint8_t *base = (const volatile uint8_t *)&s_recorder;
    return (uint32_t)base[offset] | ((uint32_t)base[offset + 1U] << 8U) |
           ((uint32_t)base[offset + 2U] << 16U) | ((uint32_t)base[offset + 3U] << 24U);
}

/* 请求CRC覆盖 [request_seq, request_crc) 的规范化字段（含request_reserved），
 * 不含command与request_crc本身；保留字段参与CRC且必须写0。 */
static uint32_t RecorderControl_RequestCrc(void)
{
    uint32_t crc = RECORDER_CRC32_INIT;
    uint32_t offset;
    for (offset = (uint32_t)offsetof(recorder_shared_t, request_seq);
         offset < (uint32_t)offsetof(recorder_shared_t, request_crc); offset += 4U) {
        uint32_t value = RecorderControl_ReadU32(offset);
        crc = RecorderControl_Crc32Byte(crc, (uint8_t)(value & 0xFFU));
        crc = RecorderControl_Crc32Byte(crc, (uint8_t)((value >> 8U) & 0xFFU));
        crc = RecorderControl_Crc32Byte(crc, (uint8_t)((value >> 16U) & 0xFFU));
        crc = RecorderControl_Crc32Byte(crc, (uint8_t)((value >> 24U) & 0xFFU));
    }
    return crc ^ RECORDER_CRC32_INIT;
}

static bool RecorderControl_RequestReservedZero(void)
{
    uint32_t offset = (uint32_t)offsetof(recorder_shared_t, request_reserved);
    uint32_t i;
    for (i = 0U; i < RECORDER_REQUEST_RESERVED_BYTES; ++i) {
        if (((const volatile uint8_t *)&s_recorder)[offset + i] != 0U)
            return false;
    }
    return true;
}

static void RecorderControl_CopyString(volatile uint8_t *dst, uint32_t capacity, const char *src)
{
    uint32_t i;
    for (i = 0U; i < capacity; ++i)
        dst[i] = 0U;
    if (src == NULL)
        return;
    for (i = 0U; i + 1U < capacity && src[i] != '\0'; ++i)
        dst[i] = (uint8_t)src[i];
}

void RecorderControl_Init(void)
{
    volatile uint8_t *bytes = (volatile uint8_t *)&s_recorder;
    uint32_t uid[3], i;
    for (i = 0U; i < (uint32_t)sizeof(s_recorder); ++i)
        bytes[i] = 0U;
    s_recorder_control_private = (recorder_control_private_t){0};
    s_recorder.magic = RECORDER_MAGIC;
    s_recorder.abi = RECORDER_ABI;
    /* 初始化引用只读布局表，避免链接裁剪；字段数不符则不报告有效结构尺寸。 */
    s_recorder.struct_size = (RecorderControl_LayoutFieldCount() == (uint32_t)RECORDER_FIELD_COUNT)
                                 ? (uint32_t)sizeof(recorder_shared_t)
                                 : 0U;
    s_recorder.ring_capacity = WAVEFORM_RING_CAPACITY;
    s_recorder.ring_address = (uint32_t)(uintptr_t)g_waveform_ring;
    RecorderControl_CopyString(s_recorder.firmware_version, RECORDER_FIRMWARE_VERSION_BYTES,
                               g_firmware_version);
    RecorderControl_CopyString(s_recorder.firmware_build, RECORDER_FIRMWARE_BUILD_BYTES,
                               g_firmware_build);
    Board_McuUid(uid);
    for (i = 0U; i < 3U; ++i) {
        s_recorder.mcu_uid[i * 4U] = (uint8_t)(uid[i] & 0xFFU);
        s_recorder.mcu_uid[i * 4U + 1U] = (uint8_t)((uid[i] >> 8U) & 0xFFU);
        s_recorder.mcu_uid[i * 4U + 2U] = (uint8_t)((uid[i] >> 16U) & 0xFFU);
        s_recorder.mcu_uid[i * 4U + 3U] = (uint8_t)((uid[i] >> 24U) & 0xFFU);
    }
    s_recorder.state = (uint32_t)WaveformRecorder_State();
    __DMB();
}

static bool RecorderControl_MatchesCurrent(uint32_t nonce_lo, uint32_t nonce_hi, uint32_t capture_id)
{
    return s_recorder_control_private.current_capture_id != 0U &&
           nonce_lo == s_recorder_control_private.current_nonce_lo &&
           nonce_hi == s_recorder_control_private.current_nonce_hi &&
           capture_id == s_recorder_control_private.current_capture_id;
}

static uint32_t RecorderControl_Arm(const recorder_context_t *context)
{
    waveform_config_t config;
    uint32_t id;
    if (WaveformRecorder_State() != WAVEFORM_STATE_IDLE)
        return (uint32_t)BOARD_BUSY;
    config.post_ms = s_recorder.post_ms;
    config.dc_shift = s_recorder.dc_shift;
    config.rms_points = s_recorder.rms_points;
    config.min_rms = s_recorder.min_rms;
    config.noise_mult_q8 = s_recorder.noise_mult_q8;
    config.confirm_points = s_recorder.confirm_points;
    if (!WaveformRecorder_ConfigValid(&config) ||
        (s_recorder.nonce_lo == 0U && s_recorder.nonce_hi == 0U))
        return (uint32_t)BOARD_INVALID;
    if ((context->qualification & RECORDER_QUAL_REQUIRED) != RECORDER_QUAL_REQUIRED)
        return (uint32_t)BOARD_NOT_READY;
    if (!WaveformRecorder_Arm(&config, context->segment))
        return (uint32_t)BOARD_CONFLICT;
    id = s_recorder_control_private.capture_counter + 1U;
    if (id == 0U)
        id = 1U; /* 跳过0：0保留为“无当前录制” */
    s_recorder_control_private.capture_counter = id;
    s_recorder_control_private.current_nonce_lo = s_recorder.nonce_lo;
    s_recorder_control_private.current_nonce_hi = s_recorder.nonce_hi;
    s_recorder_control_private.current_capture_id = id;
    s_recorder_control_private.arm_segment = context->segment;
    s_recorder_control_private.arm_config_generation = context->config_generation;
    s_recorder_control_private.arm_power_generation = context->power_generation;
    s_recorder_control_private.arm_adc_generation = context->adc_generation;
    s_recorder_control_private.arm_overruns = context->overruns;
    s_recorder_control_private.arm_dma_errors = context->dma_errors;
    s_recorder_control_private.arm_clock_errors = context->clock_errors;
    s_recorder_control_private.arm_read_dropped = context->read_dropped;
    s_recorder_control_private.arm_read_overwritten = context->read_overwritten;
    s_recorder_control_private.arm_vdda_mv = context->vdda_mv;
    s_recorder_control_private.arm_reference_mv = context->reference_mv;
    s_recorder_control_private.freeze_published = 0U;
    return (uint32_t)BOARD_OK;
}

static uint32_t RecorderControl_Cancel(const recorder_context_t *context)
{
    waveform_state_t state = WaveformRecorder_State();
    uint32_t scope = s_recorder.cancel_scope;
    (void)context;
    if (scope != (uint32_t)RECORDER_CANCEL_WAITING && scope != (uint32_t)RECORDER_CANCEL_POST)
        return (uint32_t)BOARD_INVALID;
    if (!RecorderControl_MatchesCurrent(s_recorder.nonce_lo, s_recorder.nonce_hi, s_recorder.capture_id))
        return (uint32_t)BOARD_EXPIRED;
    switch (state) {
    case WAVEFORM_STATE_WARMUP:
    case WAVEFORM_STATE_ARMED:
        WaveformRecorder_Abort(WAVEFORM_REASON_CANCELLED);
        return (uint32_t)BOARD_OK;
    case WAVEFORM_STATE_POST:
        if (scope == (uint32_t)RECORDER_CANCEL_POST) {
            WaveformRecorder_Abort(WAVEFORM_REASON_CANCELLED);
            return (uint32_t)BOARD_OK;
        }
        /* 已进入POST：默认取消返回BUSY，由主机改为“当前一发完成后停止”。 */
        return (uint32_t)BOARD_BUSY;
    case WAVEFORM_STATE_FINALIZING:
    case WAVEFORM_STATE_READY:
    case WAVEFORM_STATE_ABORTED:
        return (uint32_t)BOARD_CONFLICT;
    case WAVEFORM_STATE_IDLE:
    default:
        return (uint32_t)BOARD_EXPIRED;
    }
}

static uint32_t RecorderControl_Release(const recorder_context_t *context)
{
    waveform_state_t state = WaveformRecorder_State();
    (void)context;
    if (!RecorderControl_MatchesCurrent(s_recorder.nonce_lo, s_recorder.nonce_hi, s_recorder.capture_id))
        return (uint32_t)BOARD_EXPIRED;
    if (state != WAVEFORM_STATE_READY && state != WAVEFORM_STATE_ABORTED)
        return state == WAVEFORM_STATE_IDLE ? (uint32_t)BOARD_EXPIRED : (uint32_t)BOARD_CONFLICT;
    if (!WaveformRecorder_Release())
        return (uint32_t)BOARD_CONFLICT;
    s_recorder_control_private.current_nonce_lo = 0U;
    s_recorder_control_private.current_nonce_hi = 0U;
    s_recorder_control_private.current_capture_id = 0U;
    s_recorder_control_private.freeze_published = 0U;
    return (uint32_t)BOARD_OK;
}

static uint32_t RecorderControl_Execute(uint32_t opcode, const recorder_context_t *context)
{
    switch (opcode) {
    case (uint32_t)RECORDER_OPCODE_ARM:
        return RecorderControl_Arm(context);
    case (uint32_t)RECORDER_OPCODE_CANCEL:
        return RecorderControl_Cancel(context);
    case (uint32_t)RECORDER_OPCODE_RELEASE:
        return RecorderControl_Release(context);
    default:
        return (uint32_t)BOARD_INVALID;
    }
}

static void RecorderControl_HandleMailbox(const recorder_context_t *context)
{
    uint32_t before = s_recorder.command;
    uint32_t after, seq, crc;
    if (before == 0U)
        return;
    seq = s_recorder.request_seq;
    crc = RecorderControl_RequestCrc();
    after = s_recorder.command;
    if (seq == 0U || before != after || before != seq || crc != s_recorder.request_crc) {
        /* 部分写入或CRC不符：不执行，保持等待主机完整提交。 */
        return;
    }
    if (seq == s_recorder_control_private.last_seq) {
        if (crc == s_recorder_control_private.last_digest) {
            /* 完全相同重传：只返回原应答，不重复布防/取消/释放。 */
            if (s_recorder.ack_seq != seq || s_recorder.result != s_recorder_control_private.last_result) {
                s_recorder_control_private.pending_ack = seq;
                s_recorder_control_private.pending_result = s_recorder_control_private.last_result;
            }
        } else if (s_recorder.ack_seq != seq || s_recorder.result != (uint32_t)BOARD_CONFLICT) {
            /* 同序号不同内容：返回冲突，不改状态也不覆盖原摘要。 */
            s_recorder_control_private.pending_ack = seq;
            s_recorder_control_private.pending_result = (uint32_t)BOARD_CONFLICT;
        }
        return;
    }
    s_recorder_control_private.last_seq = seq;
    s_recorder_control_private.last_digest = crc;
    s_recorder_control_private.last_result = RecorderControl_RequestReservedZero()
                                                 ? RecorderControl_Execute(s_recorder.opcode, context)
                                                 : (uint32_t)BOARD_INVALID;
    s_recorder_control_private.pending_ack = seq;
    s_recorder_control_private.pending_result = s_recorder_control_private.last_result;
}

/* 只中止尚未完成（WARMUP/ARMED/POST）的窗口；READY/ABORTED/FINALIZING不受影响。
 * 原因顺序固定为 段(3)->丢样(4)->代次(5)->资格(6)，保留首个原因。 */
static void RecorderControl_CheckContinuity(const recorder_context_t *context)
{
    const recorder_control_private_t *p = &s_recorder_control_private;
    if (context->segment != p->arm_segment) {
        WaveformRecorder_Abort(WAVEFORM_REASON_SEGMENT);
        return;
    }
    if (context->overruns != p->arm_overruns || context->dma_errors != p->arm_dma_errors ||
        context->clock_errors != p->arm_clock_errors || context->read_dropped != p->arm_read_dropped ||
        context->read_overwritten != p->arm_read_overwritten) {
        /* BUSY/read-retry不计入丢样，不触发中止。 */
        WaveformRecorder_Abort(WAVEFORM_REASON_STREAM_ERROR);
        return;
    }
    if (context->config_generation != p->arm_config_generation ||
        context->power_generation != p->arm_power_generation ||
        context->adc_generation != p->arm_adc_generation) {
        WaveformRecorder_Abort(WAVEFORM_REASON_GENERATION);
        return;
    }
    if ((context->qualification & RECORDER_QUAL_REQUIRED) != RECORDER_QUAL_REQUIRED)
        WaveformRecorder_Abort(WAVEFORM_REASON_QUALIFICATION);
}

/* 冻结描述符发布：修改前置奇数，屏障后写字段，完成后置偶数。 */
static void RecorderControl_PublishFreeze(void)
{
    waveform_descriptor_t descriptor;
    recorder_control_private_t *p = &s_recorder_control_private;
    uint32_t seq = s_recorder.freeze_publish_seq;
    WaveformRecorder_GetDescriptor(&descriptor);
    s_recorder.freeze_publish_seq = seq + 1U;
    __DMB();
    s_recorder.f_nonce_lo = p->current_nonce_lo;
    s_recorder.f_nonce_hi = p->current_nonce_hi;
    s_recorder.f_capture_id = p->current_capture_id;
    s_recorder.f_segment = p->arm_segment;
    s_recorder.f_window_first_lo = (uint32_t)(descriptor.window_first & 0xFFFFFFFFU);
    s_recorder.f_window_first_hi = (uint32_t)(descriptor.window_first >> 32U);
    s_recorder.f_trigger_lo = (uint32_t)(descriptor.trigger_abs & 0xFFFFFFFFU);
    s_recorder.f_trigger_hi = (uint32_t)(descriptor.trigger_abs >> 32U);
    s_recorder.f_first_tick_lo = (uint32_t)(descriptor.first_tick & 0xFFFFFFFFU);
    s_recorder.f_first_tick_hi = (uint32_t)(descriptor.first_tick >> 32U);
    s_recorder.f_points = descriptor.points;
    s_recorder.f_oldest_offset = descriptor.oldest_offset;
    s_recorder.f_trigger_index = descriptor.trigger_index;
    s_recorder.f_crc32 = descriptor.crc32;
    s_recorder.f_vdda_mv = p->arm_vdda_mv;
    s_recorder.f_reference_mv = p->arm_reference_mv;
    s_recorder.f_config_generation = p->arm_config_generation;
    s_recorder.f_power_generation = p->arm_power_generation;
    s_recorder.f_adc_generation = p->arm_adc_generation;
    s_recorder.f_sample_hz = (uint32_t)WAVEFORM_SAMPLE_HZ;
    s_recorder.f_channel = (uint32_t)BOARD_ADC_STREAM_NUMBER;
    s_recorder.f_differential = 1U;
    s_recorder.f_zero_code = (uint32_t)BOARD_ADC_ZERO_CODE;
    s_recorder.f_resolution_bits = (uint32_t)BOARD_ADC_RESOLUTION_BITS;
    s_recorder.f_oversampling_ratio = (uint32_t)BOARD_ADC_OVERSAMPLING_RATIO;
    s_recorder.f_oversampling_shift = (uint32_t)BOARD_ADC_OVERSAMPLING_SHIFT;
    s_recorder.f_sample_cycles_x10 = (uint32_t)BOARD_ADC_SAMPLE_CYCLES_X10;
    s_recorder.f_post_ms = descriptor.config.post_ms;
    s_recorder.f_dc_shift = descriptor.config.dc_shift;
    s_recorder.f_rms_points = descriptor.config.rms_points;
    s_recorder.f_min_rms = descriptor.config.min_rms;
    s_recorder.f_noise_mult_q8 = descriptor.config.noise_mult_q8;
    s_recorder.f_confirm_points = descriptor.config.confirm_points;
    s_recorder.f_dc_q16 = descriptor.dc_q16;
    s_recorder.f_noise_rms_q8 = descriptor.noise_rms_q8;
    s_recorder.f_threshold_q8 = descriptor.threshold_q8;
    s_recorder.f_min_code = descriptor.min_code;
    s_recorder.f_max_code = descriptor.max_code;
    s_recorder.f_overruns = p->arm_overruns;
    s_recorder.f_dma_errors = p->arm_dma_errors;
    s_recorder.f_clock_errors = p->arm_clock_errors;
    s_recorder.f_read_dropped = p->arm_read_dropped;
    s_recorder.f_read_overwritten = p->arm_read_overwritten;
    __DMB();
    s_recorder.freeze_publish_seq = seq + 2U;
    __DMB();
}

static void RecorderControl_SyncStatus(const recorder_context_t *context)
{
    const recorder_control_private_t *p = &s_recorder_control_private;
    s_recorder.heartbeat = context->now_ms;
    s_recorder.state = (uint32_t)WaveformRecorder_State();
    s_recorder.reason = (uint32_t)WaveformRecorder_Reason();
    s_recorder.current_nonce_lo = p->current_nonce_lo;
    s_recorder.current_nonce_hi = p->current_nonce_hi;
    s_recorder.current_capture_id = p->current_capture_id;
    s_recorder.progress_warmup = WaveformRecorder_ProgressWarmup();
    s_recorder.progress_post = WaveformRecorder_ProgressPost();
    s_recorder.qualification = context->qualification;
    s_recorder.sample_count = WaveformRecorder_SampleCount();
}

void RecorderControl_Service(const recorder_context_t *context)
{
    waveform_state_t state;
    if (context == NULL)
        return;
    RecorderControl_HandleMailbox(context);
    /* 至多一份CRC工作：每轮最多256字节。 */
    WaveformRecorder_Service();
    state = WaveformRecorder_State();
    if (state == WAVEFORM_STATE_WARMUP || state == WAVEFORM_STATE_ARMED ||
        state == WAVEFORM_STATE_POST)
        RecorderControl_CheckContinuity(context);
    state = WaveformRecorder_State();
    if (state == WAVEFORM_STATE_READY && s_recorder_control_private.freeze_published == 0U) {
        RecorderControl_PublishFreeze();
        s_recorder_control_private.freeze_published = 1U;
    }
    RecorderControl_SyncStatus(context);
    /* 先发布结果/状态，内存屏障，最后发布ack_seq。 */
    if (s_recorder_control_private.pending_ack != 0U) {
        s_recorder.result = s_recorder_control_private.pending_result;
        __DMB();
        s_recorder.ack_seq = s_recorder_control_private.pending_ack;
        __DMB();
        s_recorder_control_private.pending_ack = 0U;
    }
}

bool RecorderControl_IsOccupying(void)
{
    return WaveformRecorder_State() != WAVEFORM_STATE_IDLE;
}

void RecorderControl_AbortUnfinished(waveform_reason_t reason)
{
    WaveformRecorder_Abort(reason);
}
