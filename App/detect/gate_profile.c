#include "gate_profile.h"
#include <string.h>

_Static_assert(sizeof(uint16_t) == 2U && sizeof(uint32_t) == 4U && sizeof(int16_t) == 2U,
               "profile scalar widths");
_Static_assert(__builtin_offsetof(gate_profile_t, algorithm_id) == 8U, "profile offset");
_Static_assert(__builtin_offsetof(gate_profile_t, template_q14) == 116U, "template offset");
_Static_assert(__builtin_offsetof(gate_profile_t, reference_note) == 184U, "note offset");
_Static_assert(__builtin_offsetof(gate_profile_t, crc32) == GATE_PROFILE_CRC_OFFSET, "crc offset");

uint32_t GateProfile_Crc32(const void *data, uint32_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = UINT32_MAX;
    if (p == NULL) return 0U;
    for (uint32_t i = 0U; i < size; ++i) {
        crc ^= p[i];
        for (uint32_t b = 0U; b < 8U; ++b) {
            crc = (crc >> 1U) ^ ((crc & 1U) ? UINT32_C(0xEDB88320) : 0U);
        }
    }
    return ~crc;
}

bool GateProfile_IsProvisional(const gate_profile_t *profile)
{
    return profile != NULL && (profile->flags & GATE_PROFILE_FLAG_PROVISIONAL) != 0U;
}

bool GateProfile_SpeedAuthorized(const gate_profile_t *profile)
{
    return profile != NULL &&
        (profile->flags & GATE_PROFILE_FLAG_SPEED_AUTHORIZED) != 0U &&
        (profile->flags & GATE_PROFILE_FLAG_PROVISIONAL) == 0U;
}

gate_profile_error_t GateProfile_Validate(const gate_profile_t *profile)
{
    int32_t delta;
    if (profile == NULL) return GATE_PROFILE_ERR_NULL;
    if (profile->magic != GATE_PROFILE_MAGIC) return GATE_PROFILE_ERR_MAGIC;
    if (profile->schema != GATE_PROFILE_SCHEMA) return GATE_PROFILE_ERR_SCHEMA;
    if (profile->size_bytes != GATE_PROFILE_SIZE) return GATE_PROFILE_ERR_SIZE;
    if (GateProfile_Crc32(profile, GATE_PROFILE_CRC_OFFSET) != profile->crc32)
        return GATE_PROFILE_ERR_CRC;
    if (profile->algorithm_id != GATE_ALGORITHM_ID ||
        profile->sample_hz != GATE_PROFILE_SAMPLE_HZ ||
        profile->fir_id != GATE_FIR_ID || profile->template_id != GATE_TEMPLATE_ID ||
        profile->profile_id == 0U || profile->optical_assembly_id == 0U)
        return GATE_PROFILE_ERR_ID;
    if ((profile->flags & ~GATE_PROFILE_FLAG_KNOWN) != 0U)
        return GATE_PROFILE_ERR_RANGE;
    delta = (int32_t)profile->delta_q16_samples;
    if (profile->length_um_q16 == 0U || delta < 0 ||
        profile->min_width_points < GATE_PROFILE_MIN_WIDTH_POINTS ||
        profile->max_width_points < profile->min_width_points ||
        profile->max_width_points > GATE_PROFILE_MAX_WIDTH_POINTS ||
        profile->width_min_q16 < (uint32_t)profile->min_width_points * 65536UL ||
        profile->width_max_q16 <= profile->width_min_q16 ||
        profile->width_max_q16 > (uint32_t)profile->max_width_points * 65536UL ||
        profile->delta_q16_samples >= profile->width_min_q16 ||
        profile->speed_min_mm_s < GATE_PROFILE_MIN_SPEED_MM_S ||
        profile->speed_max_mm_s <= profile->speed_min_mm_s ||
        profile->speed_max_mm_s > GATE_PROFILE_MAX_SPEED_MM_S ||
        profile->thr_w4_codes == 0U || profile->thr_w16_codes == 0U ||
        profile->thr_w4_codes > GATE_PROFILE_ADC_MAX_CODE ||
        profile->thr_w16_codes > GATE_PROFILE_ADC_MAX_CODE ||
        profile->thr_w4_nominal == 0U || profile->thr_w16_nominal == 0U ||
        profile->thr_w4_nominal > GATE_PROFILE_ADC_MAX_CODE ||
        profile->thr_w16_nominal > GATE_PROFILE_ADC_MAX_CODE ||
        profile->min_jump_codes == 0U || profile->rescue_min_jump_codes == 0U ||
        profile->min_jump_codes > GATE_PROFILE_ADC_MAX_CODE ||
        profile->rescue_min_jump_codes > profile->min_jump_codes ||
        profile->min_pair_gap == 0U ||
        profile->max_pair_gap <= profile->min_pair_gap ||
        profile->max_pair_gap > GATE_PROFILE_MAX_WIDTH_POINTS ||
        profile->guard_ratio_q8 > 256U ||
        (((profile->flags & GATE_PROFILE_FLAG_GUARD) != 0U) && profile->guard_ratio_q8 == 0U) ||
        profile->jump_ratio_min_q8 >= profile->jump_ratio_max_q8 ||
        profile->asymmetry_min_q8 >= profile->asymmetry_max_q8 ||
        profile->edge_ratio_min_q12 >= profile->edge_ratio_max_q12 ||
        profile->fill_min_q8 > 256U ||
        profile->fill_relaxed_q8 > profile->fill_min_q8 ||
        profile->fill_ratio_q8 > 256U || profile->drop_relax_q8 > 256U ||
        profile->width_relax_points > profile->max_width_points ||
        profile->shape_max_rms_q8 == 0U || profile->shape_max_rms_q8 > 256U ||
        profile->shape_rescue_rms_q8 == 0U ||
        profile->shape_rescue_rms_q8 > profile->shape_max_rms_q8 ||
        profile->tail_min_codes > GATE_PROFILE_ADC_MAX_CODE ||
        profile->max_exceed_points < 2U ||
        profile->max_exceed_points > GATE_PROFILE_MAX_EXCEED_POINTS ||
        profile->reserved16 != 0U || profile->reserved32 != 0U)
        return GATE_PROFILE_ERR_RANGE;
    return GATE_PROFILE_OK;
}

bool GateProfile_Parse(const uint8_t *bytes, uint32_t length, gate_profile_t *out,
                       gate_profile_error_t *error)
{
    gate_profile_error_t err = GATE_PROFILE_OK;
    if (bytes == NULL || out == NULL) {
        err = GATE_PROFILE_ERR_NULL;
    } else if (length != GATE_PROFILE_SIZE) {
        err = GATE_PROFILE_ERR_FRAME;
    } else {
        memcpy(out, bytes, sizeof(*out));
        err = GateProfile_Validate(out);
    }
    if (error != NULL) *error = err;
    return err == GATE_PROFILE_OK;
}
