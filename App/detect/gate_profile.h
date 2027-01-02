#ifndef APP_GATE_PROFILE_H
#define APP_GATE_PROFILE_H

#include <stdbool.h>
#include <stdint.h>

/* 版本化 GateProfile 固定 ABI（256 B，≤1024 B 包上限）。
 * 由研究分支 tools/build_gate_profile.py 生成；生产只读导入，不在固件内改系数。
 * 模板为 Q14 int16（允许小于 0 或大于 1，不使用无法表示 1 以上的 Q15）。
 * 速度模型：w_samples = length_um*100/speed_mm_s + delta_samples，
 * 全部宽度/延时使用 Q16 定点；L_mm 存为 um Q16。 */
#define GATE_PROFILE_MAGIC UINT32_C(0x31525047) /* "GPR1" */
#define GATE_PROFILE_SCHEMA 1U
#define GATE_PROFILE_SIZE 256U
#define GATE_PROFILE_CRC_OFFSET 248U
#define GATE_PROFILE_NOTE_BYTES 64U
#define GATE_PROFILE_TEMPLATE_POINTS 17U
#define GATE_PROFILE_SAMPLE_HZ 100000U
#define GATE_ALGORITHM_ID UINT32_C(0x00010001)
#define GATE_FIR_ID 1U
#define GATE_TEMPLATE_ID 1U

/* 当前扫描几何/历史预算的硬边界；参数包只能在此范围内收窄。 */
#define GATE_PROFILE_MIN_WIDTH_POINTS GATE_PROFILE_TEMPLATE_POINTS
#define GATE_PROFILE_MAX_WIDTH_POINTS 1800U
#define GATE_PROFILE_MAX_EXCEED_POINTS 256U
#define GATE_PROFILE_ADC_MAX_CODE 4095U
#define GATE_PROFILE_MIN_SPEED_MM_S 1000U
#define GATE_PROFILE_MAX_SPEED_MM_S 40000U

#define GATE_PROFILE_FLAG_PROVISIONAL (1UL << 0)
#define GATE_PROFILE_FLAG_SPEED_AUTHORIZED (1UL << 1)
#define GATE_PROFILE_FLAG_SENSITIVE (1UL << 2)
#define GATE_PROFILE_FLAG_GUARD (1UL << 3)
#define GATE_PROFILE_FLAG_KNOWN (0x0FUL)

typedef struct {
    uint32_t magic;
    uint16_t schema;
    uint16_t size_bytes;
    uint32_t algorithm_id;
    uint32_t profile_id;
    uint32_t sample_hz;
    uint32_t fir_id;
    uint32_t template_id;
    uint32_t optical_assembly_id;
    uint32_t flags;
    uint32_t length_um_q16;
    uint32_t delta_q16_samples; /* 有符号 Q16 采样单位，按 u32 位型保存 */
    uint32_t width_min_q16;
    uint32_t width_max_q16;
    uint32_t speed_min_mm_s;
    uint32_t speed_max_mm_s;
    uint16_t thr_w4_codes;
    uint16_t thr_w16_codes;
    uint16_t thr_w4_nominal;
    uint16_t thr_w16_nominal;
    uint16_t min_jump_codes;
    uint16_t rescue_min_jump_codes;
    uint16_t min_width_points;
    uint16_t max_width_points;
    uint16_t min_pair_gap;
    uint16_t max_pair_gap;
    uint16_t guard_ratio_q8;
    uint16_t jump_ratio_min_q8;
    uint16_t jump_ratio_max_q8;
    uint16_t asymmetry_min_q8;
    uint16_t asymmetry_max_q8;
    uint16_t edge_ratio_min_q12;
    uint16_t edge_ratio_max_q12;
    uint16_t fill_min_q8;
    uint16_t fill_relaxed_q8;
    uint16_t fill_ratio_q8;
    uint16_t drop_relax_q8;
    uint16_t width_relax_points;
    uint16_t shape_max_rms_q8;
    uint16_t shape_rescue_rms_q8;
    uint16_t tail_min_codes;
    uint16_t tail_min_ratio_q16;
    uint16_t max_exceed_points;
    uint16_t reserved16;
    int16_t template_q14[2][GATE_PROFILE_TEMPLATE_POINTS];
    char reference_note[GATE_PROFILE_NOTE_BYTES];
    uint32_t crc32;
    uint32_t reserved32;
} gate_profile_t;

_Static_assert(sizeof(gate_profile_t) == GATE_PROFILE_SIZE, "GateProfile ABI size");

uint32_t GateProfile_Crc32(const void *data, uint32_t size);
typedef enum {
    GATE_PROFILE_OK = 0,
    GATE_PROFILE_ERR_NULL,
    GATE_PROFILE_ERR_MAGIC,
    GATE_PROFILE_ERR_SCHEMA,
    GATE_PROFILE_ERR_SIZE,
    GATE_PROFILE_ERR_CRC,
    GATE_PROFILE_ERR_ID,
    GATE_PROFILE_ERR_RANGE,
    GATE_PROFILE_ERR_FRAME
} gate_profile_error_t;
gate_profile_error_t GateProfile_Validate(const gate_profile_t *profile);
bool GateProfile_Parse(const uint8_t *bytes, uint32_t length, gate_profile_t *out,
                       gate_profile_error_t *error);
bool GateProfile_IsProvisional(const gate_profile_t *profile);
bool GateProfile_SpeedAuthorized(const gate_profile_t *profile);

#endif
