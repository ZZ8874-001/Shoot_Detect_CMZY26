#ifndef APP_CALIBRATION_RECORD_H
#define APP_CALIBRATION_RECORD_H
#include "highpass_cal.h"
#define CAL_RECORD_SCHEMA_LEGACY 1U
#define CAL_RECORD_SCHEMA_CURRENT 2U
/* v2早/晚段τ采用本次桶均值峰谷；负载大小不变，v1历史结果保留原计算口径。 */
typedef struct {
    uint32_t schema, size, sample_hz, channel;
    startup_cal_result_t dark, light;
    hpcal_result_t forward, reverse;
} calibration_record_t;
_Static_assert(sizeof(startup_cal_result_t)==128U,"static record ABI: bump persistent schema before changing");
_Static_assert(sizeof(hpcal_result_t)==208U,"highpass record ABI: bump persistent schema before changing");
_Static_assert(sizeof(calibration_record_t)==688U,"persistent payload ABI");
bool CalRecord_Validate(const calibration_record_t *record);
bool CalRecord_Matches(const calibration_record_t *record,const startup_cal_context_t *current);
#endif
