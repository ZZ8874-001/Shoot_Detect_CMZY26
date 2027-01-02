#include "gate_package.h"
#include <stddef.h>

_Static_assert(offsetof(gate_package_t, optical) == 16U, "package optical offset");
_Static_assert(offsetof(gate_package_t, profile) == 704U, "package profile offset");

bool GatePackage_Validate(const gate_package_t *package)
{
    if (package == NULL) return false;
    if (package->schema != GATE_PACKAGE_SCHEMA ||
        package->size != sizeof(gate_package_t) ||
        package->reserved != 0U ||
        (package->flags & ~GATE_PACKAGE_FLAGS_KNOWN) != 0U ||
        package->flags == 0U)
        return false;
    if ((package->flags & GATE_PACKAGE_FLAGS_OPTICAL) != 0U &&
        !CalRecord_Validate(&package->optical))
        return false;
    if ((package->flags & GATE_PACKAGE_FLAGS_PROFILE) != 0U &&
        GateProfile_Validate(&package->profile) != GATE_PROFILE_OK)
        return false;
    return true;
}

bool GatePackage_ValidateBytes(const void *payload, uint32_t length)
{
    return payload != NULL && length == sizeof(gate_package_t) &&
           GatePackage_Validate((const gate_package_t *)payload);
}
