#ifndef APP_GATE_PROFILE_STORE_H
#define APP_GATE_PROFILE_STORE_H

#include <stdbool.h>
#include <stdint.h>
#include "gate_profile.h"
#include "gate_package.h"

/* 运行参数区（≤1024 B）与 J-Link 暂存区（≤1024 B）分离。
 * 生产不从研究分支改运行系数；暂存区由主机写入 profile/length/revision/crc32 后
 * 由命令18原子校验应用；Flash 保存走 schema3 包。 */
typedef enum {
    GATE_PROFILE_SOURCE_NONE = 0,
    GATE_PROFILE_SOURCE_BUILTIN = 1,
    GATE_PROFILE_SOURCE_FLASH = 2,
    GATE_PROFILE_SOURCE_STAGING = 3
} gate_profile_source_t;

typedef struct {
    uint32_t revision; /* 主机最后写入的暂存版本/命令18参数 */
    uint32_t length;   /* 必须为 256 */
    uint32_t crc32;    /* 与 GateProfile 内 crc32 一致（覆盖前248 B） */
    uint32_t magic;    /* 写入完成标记，必须为 GATE_STAGING_MAGIC（最后写） */
    gate_profile_t profile;
} gate_profile_staging_t;
_Static_assert(sizeof(gate_profile_staging_t) <= 1024U, "staging budget");
_Static_assert(sizeof(gate_profile_staging_t) == 272U, "staging ABI");

#define GATE_STAGING_MAGIC UINT32_C(0x47415453) /* "GATS" */

typedef enum {
    GATE_STORE_OK = 0,
    GATE_STORE_ERR_NOT_READY,
    GATE_STORE_ERR_STAGING_FRAME,
    GATE_STORE_ERR_PROFILE,
    GATE_STORE_ERR_CRC
} gate_profile_store_error_t;

extern volatile gate_profile_staging_t s_gate_staging;

void GateProfileStore_Init(void);
const gate_profile_t *GateProfileStore_Active(void);
gate_profile_source_t GateProfileStore_Source(void);
uint32_t GateProfileStore_Generation(void);
bool GateProfileStore_Adopt(const gate_profile_t *profile, gate_profile_source_t source,
                            gate_profile_store_error_t *error);
gate_profile_store_error_t GateProfileStore_ApplyStaging(uint32_t revision);
gate_profile_store_error_t GateProfileStore_ValidateStaging(uint32_t revision);
bool GateProfileStore_BuildPackage(gate_profile_t *out);
uint32_t GateProfileStore_ActiveCrc32(void);

#endif
