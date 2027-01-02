#include "cal_store.h"
#include "gate_package.h"
#include "gate_profile.h"
#include "cal_record_fixture.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t memory[2U * CAL_STORE_SLOT_SIZE];
static uint32_t calls, op_calls, op_cut, op_partial;

extern const uint8_t g_gate_profile_builtin[GATE_PROFILE_SIZE];

static bool Operation(uint32_t off, const uint8_t *data, uint32_t size, bool erase)
{
    bool broken = (++op_calls == op_cut);
    uint32_t n = broken ? (op_partial < size ? op_partial : size) : size;
    for (uint32_t i = 0U; i < n; ++i) {
        if (erase) memory[off + i] = 0xFFU;
        else {
            assert((memory[off + i] & data[i]) == data[i]);
            memory[off + i] &= data[i];
        }
    }
    return !broken;
}
bool CalFlash_Read(uint32_t address, void *data, uint32_t size)
{
    uint32_t off = address - CAL_STORE_BASE;
    assert(off <= sizeof(memory) - size);
    memcpy(data, memory + off, size);
    return true;
}
bool CalFlash_Erase(uint32_t a)
{
    uint32_t off = a - CAL_STORE_BASE;
    assert(off <= sizeof(memory) - CAL_STORE_PAGE_SIZE);
    ++calls;
    return Operation(off, NULL, CAL_STORE_PAGE_SIZE, true);
}
bool CalFlash_Program(uint32_t a, uint64_t d)
{
    uint32_t off = a - CAL_STORE_BASE;
    assert((a & 7U) == 0U && off <= sizeof(memory) - 8U);
    ++calls;
    return Operation(off, (const uint8_t *)&d, 8U, false);
}
bool CalFlash_HandleNmi(void) { return false; }

static void Run(void)
{
    for (uint32_t i = 0U; i < 2000U && s_store.state != CAL_STORE_DONE &&
                            s_store.state != CAL_STORE_FAILED; ++i)
        CalStore_Service(true);
    assert(s_store.state == CAL_STORE_DONE);
}

static bool AcceptAny(const void *p, uint32_t len)
{
    if (len == sizeof(calibration_record_t)) return CalRecord_Validate((const calibration_record_t *)p);
    if (len == sizeof(gate_package_t)) return GatePackage_Validate((const gate_package_t *)p);
    return false;
}
static bool AcceptOnlyPackage(const void *p, uint32_t len)
{
    return len == sizeof(gate_package_t) && GatePackage_Validate((const gate_package_t *)p);
}

int main(void)
{
    gate_profile_t profile;
    assert(GateProfile_Parse(g_gate_profile_builtin, GATE_PROFILE_SIZE, &profile, NULL));
    gate_package_t pkg;
    memset(&pkg, 0, sizeof(pkg));
    pkg.schema = GATE_PACKAGE_SCHEMA;
    pkg.size = sizeof(pkg);
    pkg.flags = GATE_PACKAGE_FLAGS_PROFILE;
    pkg.profile = profile;
    assert(GatePackage_Validate(&pkg));
    calibration_record_t legacy = Test_Record();
    assert(CalRecord_Validate(&legacy));
    gate_package_t opt_only;
    memset(&opt_only, 0, sizeof(opt_only));
    opt_only.schema = GATE_PACKAGE_SCHEMA;
    opt_only.size = sizeof(opt_only);
    opt_only.flags = GATE_PACKAGE_FLAGS_OPTICAL;
    opt_only.optical = legacy;
    assert(GatePackage_Validate(&opt_only));

    memset(memory, 0xFF, sizeof(memory));
    CalStore_Init();
    assert(CalStore_Request(&pkg, sizeof(pkg)));
    Run();
    assert(s_store.active_slot == 0U && s_store.sequence == 1U);
    gate_package_t out;
    uint32_t len = 0U;
    CalStore_Init();
    assert(CalStore_LoadPayload(&out, sizeof(out), &len, AcceptOnlyPackage));
    assert(len == sizeof(pkg) && memcmp(&out, &pkg, sizeof(pkg)) == 0);
    /* 旧688 B光学记录只读兼容：新负载在另一副本时按语义选择。 */
    assert(CalStore_Request(&legacy, sizeof(legacy)));
    Run();
    assert(s_store.active_slot == 1U && s_store.sequence == 2U);
    CalStore_Init();
    len = 0U;
    assert(CalStore_LoadPayload(&out, sizeof(out), &len, AcceptAny));
    assert(len == sizeof(legacy) && memcmp(&out, &legacy, sizeof(legacy)) == 0 &&
           s_store.active_slot == 1U);
    /* 最新副本为旧schema，语义过滤仅接收schema3时回退旧schema3副本。 */
    CalStore_Init();
    len = 0U;
    assert(CalStore_LoadPayload(&out, sizeof(out), &len, AcceptOnlyPackage));
    assert(len == sizeof(pkg) && s_store.active_slot == 0U && s_store.slot_b == CAL_SLOT_INCOMPATIBLE);
    assert(memcmp(&out, &pkg, sizeof(pkg)) == 0);
    /* 重新选中较旧legacy副本后写入新schema3(seq3到slot0)，再验证容量不足回退legacy。 */
    CalStore_Init();
    assert(s_store.active_slot == 1U);
    assert(CalStore_Request(&pkg, sizeof(pkg)));
    Run();
    assert(s_store.active_slot == 0U && s_store.sequence == 3U);
    CalStore_Init();
    calibration_record_t loaded_legacy;
    uint32_t llen = 0U;
    assert(CalStore_LoadPayload(&loaded_legacy, sizeof(loaded_legacy), &llen, AcceptAny));
    assert(llen == sizeof(legacy) && memcmp(&loaded_legacy, &legacy, sizeof(legacy)) == 0);
    assert(s_store.active_slot == 1U && s_store.slot_a == CAL_SLOT_INCOMPATIBLE);
    /* 最新schema3副本语义无效：必须回退到旧688 B光学记录并保持旧副本。 */
    uint8_t bad[sizeof(gate_package_t)];
    memset(bad, 0x5A, sizeof(bad));
    assert(CalStore_Request(bad, sizeof(bad)));
    Run();
    assert(s_store.active_slot == 0U && s_store.sequence == 4U);
    CalStore_Init();
    llen = 0U;
    assert(CalStore_LoadPayload(&loaded_legacy, sizeof(loaded_legacy), &llen, AcceptAny));
    assert(llen == sizeof(legacy) && memcmp(&loaded_legacy, &legacy, sizeof(legacy)) == 0);
    assert(s_store.active_slot == 1U && s_store.slot_a == CAL_SLOT_INCOMPATIBLE);

    /* schema3双副本每个擦除/编程/提交阶段掉电：旧副本保持可读。 */
    uint8_t base_memory[sizeof(memory)];
    memset(memory, 0xFF, sizeof(memory));
    op_calls = 0U; op_cut = 0U; op_partial = 0U;
    CalStore_Init();
    assert(CalStore_Request(&pkg, sizeof(pkg)));
    Run();
    memcpy(base_memory, memory, sizeof(memory));
    gate_package_t pkg2 = pkg;
    pkg2.profile.profile_id = 6U;
    pkg2.profile.crc32 = GateProfile_Crc32(&pkg2.profile, GATE_PROFILE_CRC_OFFSET);
    assert(GatePackage_Validate(&pkg2));
    for (uint32_t cut = 1U; cut <= 140U; ++cut) {
        memcpy(memory, base_memory, sizeof(memory));
        CalStore_Init();
        op_calls = 0U;
        op_cut = cut;
        op_partial = (cut & 1U) ? 0U : 3U;
        assert(CalStore_Request(&pkg2, sizeof(pkg2)));
        for (uint32_t i = 0U; i < 400U && s_store.state != CAL_STORE_DONE &&
                                s_store.state != CAL_STORE_FAILED; ++i)
            CalStore_Service(true);
        CalStore_Init();
        uint32_t l2 = 0U;
        gate_package_t got;
        assert(CalStore_LoadPayload(&got, sizeof(got), &l2, AcceptOnlyPackage));
        assert(l2 == sizeof(pkg));
        assert(memcmp(&got, &pkg, sizeof(pkg)) == 0 ||
               memcmp(&got, &pkg2, sizeof(pkg2)) == 0);
    }
    printf("PASS: schema3 payload persistence, legacy 688 B read-only fallback, capacity/semantic fallback and power-cut safety\n");
    return 0;
}
