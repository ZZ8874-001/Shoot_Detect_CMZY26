#ifndef TEST_CAL_RECORD_FIXTURE_H
#define TEST_CAL_RECORD_FIXTURE_H
#include "calibration_record.h"
static calibration_record_t Test_Record(void)
{
    startup_cal_context_t c={.source=1U,.segment=2U,.config_generation=1U,.power_generation=1U,
        .adc_generation=4U,.vdda_mv=3299U,.reference_mv=1650U,.sample_hz=100000U,.resolution_bits=12U,
        .oversampling_ratio=4U,.oversampling_shift=2U,.sample_cycles_x10=125U,.channel=5U,.differential=1U,
        .zero_code=2048U,.phase=STARTUP_CAL_LIGHT,.emitter_enabled=1U,.emitter_period_us=1000U,.emitter_high_us=1000U};
    calibration_record_t r={.schema=CAL_RECORD_SCHEMA_CURRENT,.size=sizeof(r),.sample_hz=100000U,.channel=5U};
    r.light=(startup_cal_result_t){.count=100000U,.baseline_q16=2048U<<16U,.context=c};
    r.dark=r.light;r.dark.context.phase=STARTUP_CAL_DARK;r.dark.context.emitter_enabled=0U;
    r.dark.context.emitter_period_us=r.dark.context.emitter_high_us=0U;
    hpcal_config_t config;HpCal_Defaults(&config);
    r.forward=(hpcal_result_t){.job_id=5U,.direction=HPCAL_LIGHT_ON,.tau_us=50000U,.r2_ppm=938706U,
        .alpha_q31=UINT32_C(0x80000000)-429454U,.one_minus_alpha_q31=429454U,.samples=3000000U,
        .minimum=2030U,.maximum=2200U,.tau_early_us=50000U,.tau_late_us=50000U,.config=config,.context=c};
    r.reverse=r.forward;r.reverse.direction=HPCAL_LIGHT_OFF;r.reverse.r2_ppm=907526U;
    r.reverse.context=r.dark.context;
    return r;
}
#endif
