#include "gate_profile_store.h"
#include <string.h>

extern const uint8_t g_gate_profile_builtin[GATE_PROFILE_SIZE];

static struct {
    gate_profile_t active;
    gate_profile_source_t source;
    uint32_t generation;
    bool valid;
} s_profile_store;
volatile gate_profile_staging_t s_gate_staging;

void GateProfileStore_Init(void)
{
    memset(&s_profile_store, 0, sizeof(s_profile_store));
    memset((void *)&s_gate_staging, 0, sizeof(s_gate_staging));
    gate_profile_t parsed;
    gate_profile_error_t err = GATE_PROFILE_OK;
    if (GateProfile_Parse(g_gate_profile_builtin, GATE_PROFILE_SIZE, &parsed, &err)) {
        s_profile_store.active = parsed;
        s_profile_store.source = GATE_PROFILE_SOURCE_BUILTIN;
        s_profile_store.generation = 1U;
        s_profile_store.valid = true;
    }
}

const gate_profile_t *GateProfileStore_Active(void)
{
    return s_profile_store.valid ? &s_profile_store.active : NULL;
}

gate_profile_source_t GateProfileStore_Source(void)
{
    return s_profile_store.source;
}

uint32_t GateProfileStore_Generation(void)
{
    return s_profile_store.generation;
}

bool GateProfileStore_Adopt(const gate_profile_t *profile, gate_profile_source_t source,
                            gate_profile_store_error_t *error)
{
    gate_profile_error_t perr = GATE_PROFILE_OK;
    if (profile == NULL) {
        if (error != NULL) *error = GATE_STORE_ERR_PROFILE;
        return false;
    }
    perr = GateProfile_Validate(profile);
    if (perr != GATE_PROFILE_OK) {
        if (error != NULL) *error = GATE_STORE_ERR_PROFILE;
        return false;
    }
    /* 只有校验/CRC 相同的同一包不强制递增代次；重复应用 ID/内容不同需重预热。 */
    bool same = s_profile_store.valid &&
                memcmp(&s_profile_store.active, profile, sizeof(*profile)) == 0;
    s_profile_store.active = *profile;
    s_profile_store.source = source;
    s_profile_store.valid = true;
    if (!same) ++s_profile_store.generation;
    else if (s_profile_store.generation == 0U) s_profile_store.generation = 1U;
    if (error != NULL) *error = GATE_STORE_OK;
    return true;
}

gate_profile_store_error_t GateProfileStore_ValidateStaging(uint32_t revision)
{
    gate_profile_staging_t local;
    /* 按字段复制，最后写 magic 的发布顺序由主机保证；这里只读整块副本校验。 */
    local.magic = s_gate_staging.magic;
    local.revision = s_gate_staging.revision;
    local.length = s_gate_staging.length;
    local.crc32 = s_gate_staging.crc32;
    memcpy(&local.profile, (const void *)&s_gate_staging.profile, sizeof(local.profile));
    if (local.magic != GATE_STAGING_MAGIC || local.length != GATE_PROFILE_SIZE ||
        local.revision != revision || revision == 0U)
        return GATE_STORE_ERR_STAGING_FRAME;
    if (GateProfile_Validate(&local.profile) != GATE_PROFILE_OK)
        return GATE_STORE_ERR_PROFILE;
    uint32_t crc = GateProfile_Crc32(&local.profile, GATE_PROFILE_CRC_OFFSET);
    if (crc != local.crc32 || crc != local.profile.crc32)
        return GATE_STORE_ERR_CRC;
    return GATE_STORE_OK;
}

gate_profile_store_error_t GateProfileStore_ApplyStaging(uint32_t revision)
{
    gate_profile_store_error_t err = GateProfileStore_ValidateStaging(revision);
    if (err != GATE_STORE_OK) return err;
    gate_profile_staging_t local;
    memcpy(&local.profile, (const void *)&s_gate_staging.profile, sizeof(local.profile));
    if (!GateProfileStore_Adopt(&local.profile, GATE_PROFILE_SOURCE_STAGING, &err))
        return err;
    return GATE_STORE_OK;
}

bool GateProfileStore_BuildPackage(gate_profile_t *out)
{
    if (out == NULL || !s_profile_store.valid) return false;
    *out = s_profile_store.active;
    return true;
}

uint32_t GateProfileStore_ActiveCrc32(void)
{
    return s_profile_store.valid ? s_profile_store.active.crc32 : 0U;
}
