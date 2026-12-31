#include "cal_record_fixture.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    calibration_record_t r=Test_Record();assert(CalRecord_Validate(&r));
    startup_cal_context_t current=r.light.context;
    current.segment=9U;current.power_generation=50U;current.adc_generation=8U;
    assert(CalRecord_Matches(&r,&current)); /* 历史条件与本次硬件工况分开，不把旧段当当前段 */
    ++current.vdda_mv;assert(CalRecord_Matches(&r,&current));
    current.vdda_mv+=10U;assert(!CalRecord_Matches(&r,&current));current=r.light.context;
    current.reference_mv+=6U;assert(!CalRecord_Matches(&r,&current));
    r.forward.r2_ppm=899999U;assert(!CalRecord_Validate(&r));
    r.forward.r2_ppm=900000U;assert(CalRecord_Validate(&r));
    ++r.reverse.job_id;assert(!CalRecord_Validate(&r));r=Test_Record();
    r.reverse.one_minus_alpha_q31=0U;assert(!CalRecord_Validate(&r));r=Test_Record();
    r.schema=3U;assert(!CalRecord_Validate(&r));r=Test_Record();
    assert(r.schema==CAL_RECORD_SCHEMA_CURRENT&&r.forward.config.tau_spread_percent==0U);
    r.reverse.tau_early_us=41420U;r.reverse.tau_late_us=83387U;assert(CalRecord_Validate(&r));
    r.forward.tau_early_us=0U;assert(!CalRecord_Validate(&r));r=Test_Record();
    r.schema=CAL_RECORD_SCHEMA_LEGACY;
    r.forward.config.tau_spread_percent=r.reverse.config.tau_spread_percent=25U;
    assert(CalRecord_Validate(&r));
    r.forward.config.tau_spread_percent=0U;assert(!CalRecord_Validate(&r));r=Test_Record();
    r.dark.count=0U;assert(!CalRecord_Validate(&r));
    puts("PASS: persistent record ABI, legacy v1/current v2 semantics, asymmetric decay, sampling compatibility, historic context and R2 0.90 boundary");
    return 0;
}
