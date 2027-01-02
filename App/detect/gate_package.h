#ifndef APP_GATE_PACKAGE_H
#define APP_GATE_PACKAGE_H

#include "calibration_record.h"
#include "gate_profile.h"

/* Flash 负载 schema 3：可同时携带旧光学校准块和独立 GateProfile。
 * 旧 688 B schema 1/2 仅按光学校准只读加载，不能解释为速度标定。 */
#define GATE_PACKAGE_SCHEMA 3U
#define GATE_PACKAGE_FLAGS_OPTICAL (1UL << 0)
#define GATE_PACKAGE_FLAGS_PROFILE (1UL << 1)
#define GATE_PACKAGE_FLAGS_KNOWN (GATE_PACKAGE_FLAGS_OPTICAL | GATE_PACKAGE_FLAGS_PROFILE)

typedef struct {
    uint32_t schema;
    uint32_t size;
    uint32_t flags;
    uint32_t reserved;
    calibration_record_t optical;
    gate_profile_t profile;
} gate_package_t;

_Static_assert(sizeof(gate_package_t) == 960U, "schema3 payload ABI");

bool GatePackage_Validate(const gate_package_t *package);
bool GatePackage_ValidateBytes(const void *payload, uint32_t length);

#endif
