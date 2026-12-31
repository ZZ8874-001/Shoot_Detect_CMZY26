#include "startup_cal.h"
#include <assert.h>
#include <stdio.h>

static startup_config_t config;
static startup_cal_context_t context={.source=1U,.segment=7U,.config_generation=2U,
    .power_generation=3U,.adc_generation=4U,.vdda_mv=3300U,.reference_mv=1650U};
static uint64_t cursor;

static void Begin(void)
{
    StartupCal_Init(); StartupConfig_Defaults(&config); cursor=1U;
    assert(!StartupCal_Request(&config,&context,false,0U));
    assert(StartupCal_Request(&config,&context,true,0U));
}
static void Add(uint32_t a,uint32_t b)
{
    driver_sample_stats_t s={.first=cursor,.segment=context.segment,.count=64U,
        .sum=32U*(a+b),.sum_sq=32U*((uint64_t)a*a+(uint64_t)b*b),
        .minimum=a<b?a:b,.maximum=a>b?a:b};
    StartupCal_AddStats(&s); cursor+=64U;
}
static void FlatWindows(uint32_t a,uint32_t b,uint32_t windows)
{
    uint32_t i;
    for(i=0U;i<157U*windows;++i) Add(a,b);
}
int main(void)
{
    startup_cal_result_t result;
    uint32_t i,j;
    Begin(); FlatWindows(2048U,2049U,10U);
    assert(StartupCal_GetStatus()==STARTUP_CAL_CANDIDATE&&s_cal.valid==0U);
    StartupCal_Service(1005U,&context,true);
    assert(s_cal.valid==1U&&StartupCal_GetResult(&result));
    assert(result.baseline_q16==(2048UL<<16)+32768U&&result.variance_q16==16384U&&result.rms_q8==128U);
    assert(result.count==100480U&&result.first==1U);
    ++context.config_generation;StartupCal_Service(1006U,&context,true);
    assert(s_cal.valid==0U&&StartupCal_GetResult(&result));
    Begin(); FlatWindows(448U,3648U,10U);StartupCal_Service(1005U,&context,true);
    assert(s_cal.valid==1U&&StartupCal_GetResult(&result)&&result.rms_q8==409600U);
    Begin();
    for(i=0U;i<10U;++i) for(j=0U;j<157U;++j) Add(2048U+i,2048U+i);
    assert(StartupCal_GetStatus()==STARTUP_CAL_COLLECTING&&s_cal.reason==STARTUP_CAL_REASON_DRIFT);
    FlatWindows(2057U,2057U,10U);StartupCal_Service(2100U,&context,true);assert(s_cal.valid==1U);
    Begin();FlatWindows(2048U,2048U,5U);FlatWindows(2148U,2148U,5U);
    assert(s_cal.valid==0U&&StartupCal_GetStatus()==STARTUP_CAL_COLLECTING);
    Begin();FlatWindows(2048U,2048U,5U);FlatWindows(1948U,2148U,5U);
    assert(s_cal.reason==STARTUP_CAL_REASON_NOISE_CHANGE);
    Begin();FlatWindows(2048U,2048U,9U);Add(4095U,4095U);
    assert(s_cal.windows==0U&&s_cal.reason==STARTUP_CAL_REASON_CLIPPING);
    FlatWindows(2048U,2048U,5U);cursor+=64U;Add(2048U,2048U);
    assert(s_cal.windows==0U&&s_cal.reason==STARTUP_CAL_REASON_GAP);
    FlatWindows(2048U,2048U,5U);cursor-=128U;Add(2048U,2048U);
    assert(s_cal.windows==0U&&s_cal.reason==STARTUP_CAL_REASON_GAP);
    Begin();FlatWindows(2048U,2048U,10U);++context.power_generation;
    StartupCal_Service(1000U,&context,true);assert(s_cal.valid==0U&&s_cal.status==STARTUP_CAL_CANCELLED);
    Begin();FlatWindows(2048U,2048U,10U);StartupCal_Service(1000U,&context,false);assert(s_cal.valid==0U);
    Begin();FlatWindows(2048U,2048U,10U);++context.channel;
    StartupCal_Service(1000U,&context,true);assert(s_cal.valid==0U&&s_cal.status==STARTUP_CAL_CANCELLED);
    Begin();FlatWindows(2048U,2048U,10U);++context.differential;
    StartupCal_Service(1000U,&context,true);assert(s_cal.valid==0U&&s_cal.status==STARTUP_CAL_CANCELLED);
    Begin();FlatWindows(2048U,2048U,10U);++context.zero_code;
    StartupCal_Service(1000U,&context,true);assert(s_cal.valid==0U&&s_cal.status==STARTUP_CAL_CANCELLED);
    Begin();StartupCal_Service(30000U,&context,true);assert(s_cal.status==STARTUP_CAL_FAILED&&s_cal.reason==STARTUP_CAL_REASON_TIMEOUT);
    Begin();StartupCal_Cancel(STARTUP_CAL_REASON_CANCELLED);FlatWindows(2048U,2048U,10U);assert(s_cal.valid==0U);
    Begin();
    { driver_sample_stats_t bad={.first=1U,.count=65U};StartupCal_AddStats(&bad);assert(s_cal.reason==STARTUP_CAL_REASON_INVALID); }
    assert(StartupCal_Request(&config,&context,true,UINT32_MAX-499U));
    FlatWindows(2048U,2048U,10U);StartupCal_Service(500U,&context,true);
    assert(s_cal.valid==1U&&s_cal.elapsed_ms==1000U);
    config.window_points=UINT32_MAX;assert(!StartupConfig_Validate(&config));
    /* 两种工况共用统计工作区，但提交后分别保存结果，不允许混用光源配置。 */
    context.phase=STARTUP_CAL_DARK;context.emitter_enabled=0U;
    context.emitter_period_us=context.emitter_high_us=0U;
    Begin();FlatWindows(2048U,2048U,10U);StartupCal_Service(1000U,&context,true);
    {
        startup_cal_result_t dark,light;
        assert(StartupCal_GetResultForPhase(STARTUP_CAL_DARK,&dark));
        context.phase=STARTUP_CAL_LIGHT;context.emitter_enabled=1U;
        context.emitter_period_us=context.emitter_high_us=1000U;
        assert(StartupCal_Request(&config,&context,true,2000U));cursor=1U;
        FlatWindows(2180U,2181U,10U);StartupCal_Service(3000U,&context,true);
        assert(StartupCal_GetResultForPhase(STARTUP_CAL_LIGHT,&light)&&s_cal.valid==1U);
        assert(light.baseline_q16==(2180UL<<16)+32768U);
        assert(StartupCal_GetResultForPhase(STARTUP_CAL_DARK,&result)&&result.baseline_q16==dark.baseline_q16);
        --context.emitter_high_us;StartupCal_Service(3001U,&context,true);
        assert(s_cal.valid==0U&&s_cal.status==STARTUP_CAL_CANCELLED);
        assert(StartupCal_GetResultForPhase(STARTUP_CAL_LIGHT,&result)&&result.baseline_q16==light.baseline_q16);
        assert(!StartupCal_GetResultForPhase(STARTUP_CAL_PHASE_COUNT,&result));
    }
    puts("PASS: dark calibration fractional noise, bounded 64-bit arithmetic, stable high noise, drift/step/noise change, clipping, gaps/duplicates, atomic commit guards, timeout/cancel/wrap");
    return 0;
}
