#include "gate_profile.h"
#include "gate_package.h"
#include "gate_profile_store.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

extern const uint8_t g_gate_profile_builtin[GATE_PROFILE_SIZE];

static gate_profile_t Builtin(void)
{
    gate_profile_t p;
    gate_profile_error_t err = GATE_PROFILE_OK;
    assert(GateProfile_Parse(g_gate_profile_builtin, GATE_PROFILE_SIZE, &p, &err));
    assert(err == GATE_PROFILE_OK);
    return p;
}

static void Stage(const gate_profile_t *p, uint32_t revision)
{
    s_gate_staging.profile = *p;
    s_gate_staging.length = GATE_PROFILE_SIZE;
    s_gate_staging.revision = revision;
    s_gate_staging.crc32 = p->crc32;
    s_gate_staging.magic = GATE_STAGING_MAGIC;
}

int main(void)
{
    gate_profile_t p = Builtin();
    assert(p.profile_id == 1U && p.algorithm_id == GATE_ALGORITHM_ID);
    assert(p.sample_hz == GATE_PROFILE_SAMPLE_HZ && p.fir_id == GATE_FIR_ID);
    assert(GateProfile_IsProvisional(&p));
    assert(!GateProfile_SpeedAuthorized(&p));
    assert(p.crc32 == GateProfile_Crc32(&p, GATE_PROFILE_CRC_OFFSET));

    gate_profile_t bad = p;
    bad.magic ^= 1U;
    assert(GateProfile_Validate(&bad) == GATE_PROFILE_ERR_MAGIC);
    bad = p; bad.schema = 2U;
    assert(GateProfile_Validate(&bad) == GATE_PROFILE_ERR_SCHEMA);
    bad = p; bad.size_bytes = 255U;
    assert(GateProfile_Validate(&bad) == GATE_PROFILE_ERR_SIZE);
    bad = p; bad.crc32 ^= 1U;
    assert(GateProfile_Validate(&bad) == GATE_PROFILE_ERR_CRC);
    bad = p; bad.algorithm_id++;
    bad.crc32 = GateProfile_Crc32(&bad, GATE_PROFILE_CRC_OFFSET);
    assert(GateProfile_Validate(&bad) == GATE_PROFILE_ERR_ID);
    bad = p; bad.profile_id = 0U;
    bad.crc32 = GateProfile_Crc32(&bad, GATE_PROFILE_CRC_OFFSET);
    assert(GateProfile_Validate(&bad) == GATE_PROFILE_ERR_ID);
    bad = p; bad.width_min_q16 = bad.width_max_q16;
    bad.crc32 = GateProfile_Crc32(&bad, GATE_PROFILE_CRC_OFFSET);
    assert(GateProfile_Validate(&bad) == GATE_PROFILE_ERR_RANGE);
    bad = p; bad.flags |= 0x80U;
    bad.crc32 = GateProfile_Crc32(&bad, GATE_PROFILE_CRC_OFFSET);
    assert(GateProfile_Validate(&bad) == GATE_PROFILE_ERR_RANGE);
    /* CRC正确仍必须拒绝单位错误、矛盾域及超出内核预算的配置。 */
#define BAD_RANGE(field, value) do { \
    bad = p; bad.field = (value); \
    bad.crc32 = GateProfile_Crc32(&bad, GATE_PROFILE_CRC_OFFSET); \
    assert(GateProfile_Validate(&bad) == GATE_PROFILE_ERR_RANGE); \
} while (0)
    BAD_RANGE(min_width_points, 1801U);
    BAD_RANGE(max_width_points, 1U);
    BAD_RANGE(max_width_points, GATE_PROFILE_MAX_WIDTH_POINTS + 1U);
    BAD_RANGE(min_width_points, GATE_PROFILE_MIN_WIDTH_POINTS - 1U);
    BAD_RANGE(width_min_q16, 17U);
    BAD_RANGE(width_max_q16, (GATE_PROFILE_MAX_WIDTH_POINTS + 1UL) * 65536UL);
    BAD_RANGE(delta_q16_samples, p.width_min_q16);
    BAD_RANGE(speed_min_mm_s, 999U);
    BAD_RANGE(speed_max_mm_s, 40001U);
    BAD_RANGE(thr_w4_codes, 4096U);
    BAD_RANGE(thr_w16_nominal, 0U);
    BAD_RANGE(rescue_min_jump_codes, p.min_jump_codes + 1U);
    BAD_RANGE(max_pair_gap, 65535U);
    BAD_RANGE(guard_ratio_q8, 257U);
    BAD_RANGE(fill_relaxed_q8, 257U);
    BAD_RANGE(fill_ratio_q8, 257U);
    BAD_RANGE(width_relax_points, 1801U);
    BAD_RANGE(shape_max_rms_q8, 257U);
    BAD_RANGE(shape_rescue_rms_q8, p.shape_max_rms_q8 + 1U);
    BAD_RANGE(max_exceed_points, 0U);
    BAD_RANGE(max_exceed_points, 1U);
    BAD_RANGE(max_exceed_points, 257U);
    BAD_RANGE(reserved16, 1U);
    BAD_RANGE(reserved32, 1U);
#undef BAD_RANGE
    gate_profile_t edge = p;
    edge.min_width_points = GATE_PROFILE_MIN_WIDTH_POINTS;
    edge.width_min_q16 = GATE_PROFILE_MIN_WIDTH_POINTS * 65536UL;
    edge.width_max_q16 = GATE_PROFILE_MAX_WIDTH_POINTS * 65536UL;
    edge.crc32 = GateProfile_Crc32(&edge, GATE_PROFILE_CRC_OFFSET);
    assert(GateProfile_Validate(&edge) == GATE_PROFILE_OK);
    uint8_t frame[GATE_PROFILE_SIZE + 1U];
    memcpy(frame, g_gate_profile_builtin, GATE_PROFILE_SIZE);
    gate_profile_t parsed;
    gate_profile_error_t perr = GATE_PROFILE_OK;
    assert(!GateProfile_Parse(frame, GATE_PROFILE_SIZE + 1U, &parsed, &perr));
    assert(perr == GATE_PROFILE_ERR_FRAME);
    assert(!GateProfile_Parse(NULL, GATE_PROFILE_SIZE, &parsed, &perr));
    assert(perr == GATE_PROFILE_ERR_NULL);
    frame[0] ^= 0xFFU;
    assert(!GateProfile_Parse(frame, GATE_PROFILE_SIZE, &parsed, &perr));
    assert(perr == GATE_PROFILE_ERR_MAGIC);

    GateProfileStore_Init();
    assert(GateProfileStore_Source() == GATE_PROFILE_SOURCE_BUILTIN);
    assert(GateProfileStore_Active() != NULL && GateProfileStore_Active()->profile_id == 1U);
    uint32_t gen0 = GateProfileStore_Generation();
    gate_profile_t p2 = p;
    p2.profile_id = 2U;
    p2.flags |= GATE_PROFILE_FLAG_SPEED_AUTHORIZED;
    p2.flags &= ~GATE_PROFILE_FLAG_PROVISIONAL;
    p2.crc32 = GateProfile_Crc32(&p2, GATE_PROFILE_CRC_OFFSET);
    assert(GateProfile_Validate(&p2) == GATE_PROFILE_OK);
    assert(GateProfile_SpeedAuthorized(&p2));

    /* 暂存帧顺序：magic 不符/长度/版本/CRC/内容错误都必须拒绝且不改活动包。 */
    Stage(&p2, 7U);
    assert(GateProfileStore_ValidateStaging(7U) == GATE_STORE_OK);
    assert(GateProfileStore_ValidateStaging(8U) == GATE_STORE_ERR_STAGING_FRAME);
    s_gate_staging.magic = 0U;
    assert(GateProfileStore_ApplyStaging(7U) == GATE_STORE_ERR_STAGING_FRAME);
    assert(GateProfileStore_Active()->profile_id == 1U);
    s_gate_staging.magic = GATE_STAGING_MAGIC;
    s_gate_staging.length = 255U;
    assert(GateProfileStore_ApplyStaging(7U) == GATE_STORE_ERR_STAGING_FRAME);
    s_gate_staging.length = GATE_PROFILE_SIZE;
    s_gate_staging.crc32 ^= 1U;
    assert(GateProfileStore_ApplyStaging(7U) == GATE_STORE_ERR_CRC);
    Stage(&p2, 7U);
    s_gate_staging.profile.profile_id = 9U; /* 内部CRC不匹配 */
    assert(GateProfileStore_ApplyStaging(7U) == GATE_STORE_ERR_PROFILE);
    Stage(&p2, 7U);
    assert(GateProfileStore_ApplyStaging(7U) == GATE_STORE_OK);
    assert(GateProfileStore_Source() == GATE_PROFILE_SOURCE_STAGING);
    assert(GateProfileStore_Active()->profile_id == 2U);
    uint32_t gen1 = GateProfileStore_Generation();
    assert(gen1 == gen0 + 1U);
    assert(GateProfileStore_ApplyStaging(7U) == GATE_STORE_OK);
    assert(GateProfileStore_Generation() == gen1); /* 同内容重复应用不增代次 */
    assert(GateProfileStore_Adopt(&p, GATE_PROFILE_SOURCE_FLASH, NULL));
    assert(GateProfileStore_Source() == GATE_PROFILE_SOURCE_FLASH);
    assert(GateProfileStore_Generation() == gen1 + 1U);
    assert(!GateProfileStore_Adopt(&bad, GATE_PROFILE_SOURCE_FLASH, NULL));

    /* schema3 参数包：独立GateProfile；光学校验块缺失时明确无效而非伪造。 */
    gate_package_t pkg;
    memset(&pkg, 0, sizeof(pkg));
    pkg.schema = GATE_PACKAGE_SCHEMA;
    pkg.size = sizeof(pkg);
    pkg.flags = GATE_PACKAGE_FLAGS_PROFILE;
    pkg.profile = p;
    assert(GatePackage_Validate(&pkg));
    assert(GatePackage_ValidateBytes(&pkg, sizeof(pkg)));
    assert(!GatePackage_ValidateBytes(&pkg, sizeof(pkg) - 1U));
    pkg.flags = 0U;
    assert(!GatePackage_Validate(&pkg));
    pkg.flags = GATE_PACKAGE_FLAGS_PROFILE | GATE_PACKAGE_FLAGS_OPTICAL;
    assert(!GatePackage_Validate(&pkg)); /* 声称有光学块但内容全零无效 */
    pkg.flags = GATE_PACKAGE_FLAGS_PROFILE;
    pkg.reserved = 1U;
    assert(!GatePackage_Validate(&pkg));
    pkg.reserved = 0U;
    pkg.schema = 2U;
    assert(!GatePackage_Validate(&pkg));
    pkg.schema = GATE_PACKAGE_SCHEMA;
    pkg.size = 688U;
    assert(!GatePackage_Validate(&pkg));
    pkg.size = sizeof(pkg);
    pkg.profile.crc32 ^= 1U;
    assert(!GatePackage_Validate(&pkg));
    printf("PASS: GateProfile ABI/validation, staging atomic apply, package schema3 boundaries\n");
    return 0;
}
