#include "highpass_cal.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static startup_cal_context_t Context(void)
{
    return (startup_cal_context_t){.source=1U,.segment=7U,.config_generation=2U,.power_generation=3U,
        .adc_generation=4U,.vdda_mv=3300U,.reference_mv=1650U,.sample_hz=100000U,
        .resolution_bits=12U,.oversampling_ratio=4U,.oversampling_shift=2U,.sample_cycles_x10=125U,
        .channel=5U,.differential=1U,.zero_code=2048U,.phase=STARTUP_CAL_LIGHT,
        .emitter_enabled=1U,.emitter_period_us=1000U,.emitter_high_us=1000U};
}
static startup_cal_result_t Pre(hpcal_direction_t dir)
{
    startup_cal_result_t r={.count=100000U,.generation=10U,.baseline_q16=2048U<<16,.rms_q8=256U};
    r.context=Context();
    if(dir==HPCAL_LIGHT_ON) {
        r.context.phase=STARTUP_CAL_DARK;r.context.emitter_enabled=0U;
        r.context.emitter_period_us=r.context.emitter_high_us=0U;
    }
    return r;
}
static void Run(const char *kind, float tau, float amplitude, hpcal_direction_t dir, uint32_t now)
{
    startup_cal_context_t c=Context();
    startup_cal_result_t pre=Pre(dir);
    const uint64_t edge=UINT64_C(0x100001234); /* 不依赖低32位，覆盖级联/样本索引进位 */
    hpcal_config_t config=s_hpcal_config;
    assert(HpCal_StartDirection(dir,edge,edge+1U,&pre,now));
    uint64_t first=edge-64U;
    uint64_t end=edge+1U+101U+(uint64_t)config.observation_ms*100U;
    uint32_t random=123U;
    while(first<end && s_hpcal.status==HPCAL_COLLECTING) {
        uint32_t n=64U;
        if(strcmp(kind,"irregular")==0) n=1U+(uint32_t)(first%64U);
        driver_sample_stats_t s={.first=first,.segment=c.segment,.count=n,.minimum=4095U};
        for(uint32_t i=0U;i<n;++i) {
            float t=first+i>=edge?(float)(first+i-edge)/100000.0f:0.0f;
            float value=2024.25f+amplitude*expf(-t/tau);
            if(strcmp(kind,"noise")==0) {
                random=random*1664525U+1013904223U;value+=(float)(random%41U)-20.0f;
            }
            if(strcmp(kind,"double")==0) value=2024.25f+amplitude*(0.5f*expf(-t/tau)+0.5f*expf(-t/(tau*12.0f)));
            if(strncmp(kind,"flat_peak",9U)==0)
                value=2024.25f+amplitude*fminf(1.0f,2.0f*expf(-t/tau));
            if(strcmp(kind,"delayed_peak")==0)
                value=2024.25f+amplitude*(expf(-t/tau)-0.65f*expf(-t/(tau*0.15f)));
            if(strstr(kind,"offset")!=NULL)value+=1476.0f;
            if(strcmp(kind,"drift")==0) value+=t*3.0f;
            if(strcmp(kind,"clipping")==0) value=4095.0f;
            if(strcmp(kind,"constant")==0) value=2024.0f;
            if(strcmp(kind,"ring")==0) value=2024.0f+amplitude*expf(-t/tau)*cosf(20.0f*t/tau);
            uint32_t code=(uint32_t)lroundf(fmaxf(0.0f,fminf(4095.0f,value)));
            s.sum+=code;s.sum_sq+=(uint64_t)code*code;
            if(code<s.minimum)s.minimum=code;
            if(code>s.maximum)s.maximum=code;
        }
        HpCal_AddStats(&s);
        first+=n;
        if(strcmp(kind,"gap")==0 && first>edge+10000U)first+=64U;
        if(strcmp(kind,"duplicate")==0 && first>edge+10000U)HpCal_AddStats(&s);
        if(strcmp(kind,"segment")==0 && first>edge+10000U)++c.segment;
        if(strcmp(kind,"config")==0 && first>edge+10000U)++c.config_generation;
        HpCal_Service(now+(uint32_t)((first-(edge-64U))/100U),&c,true);
    }
    uint32_t fit_now=now+config.observation_ms+10U;
    for(uint32_t i=0U;i<20000U && s_hpcal.status==HPCAL_FITTING;++i)
        HpCal_Service(fit_now+i/20U,&c,true);
    if(s_hpcal.status==HPCAL_COMPLETE) {
        hpcal_result_t r;
        assert(HpCal_GetResult(dir,&r));
        bool single_pole=strcmp(kind,"double")!=0&&strncmp(kind,"flat_peak",9U)!=0&&
                         strcmp(kind,"delayed_peak")!=0;
        if(single_pole&&fabsf((float)r.tau_us/1000000.0f-tau)>tau*0.025f)
            fprintf(stderr,"bad fit kind=%s tau=%u expected=%f residual=%u R2=%u\n",kind,r.tau_us,tau,r.fit_rms_q8,r.r2_ppm);
        assert(!single_pole||fabsf((float)r.tau_us/1000000.0f-tau)<tau*0.025f);
        assert(r.alpha_q31+r.one_minus_alpha_q31==UINT32_C(0x80000000));
        assert(r.one_minus_alpha_q31!=0U && r.amplitude_q16*(amplitude>0.0f?1:-1)>0);
        assert(r.bins<320U&&r.edge_width_samples==1U&&r.samples>2999000U);
    }
}
static void Begin(void)
{
    hpcal_config_t config=s_hpcal_config;
    startup_cal_context_t c=Context();
    assert(HpCal_Begin(&config,&c));
}
int main(void)
{
    HpCal_Init();
    assert(s_hpcal_config.tau_spread_percent==0U);
    const float taus[]={0.012f,0.04f,0.25f,1.0f,3.0f,4.5f};
    for(uint32_t i=0U;i<sizeof(taus)/sizeof(taus[0]);++i) {
        Begin();Run("clean",taus[i],400.0f,HPCAL_LIGHT_ON,UINT32_MAX-1000U);
        assert(s_hpcal.status==HPCAL_COMPLETE&&s_hpcal.valid==0U);
    }
    Begin();Run("irregular",0.12f,-350.0f,HPCAL_LIGHT_OFF,0U);
    assert(s_hpcal.status==HPCAL_COMPLETE);
    Begin();Run("offset",0.012f,128.0f,HPCAL_LIGHT_ON,0U);
    assert(s_hpcal.status==HPCAL_COMPLETE);
    Begin();Run("irregular",0.12f,-350.0f,HPCAL_LIGHT_OFF,0U);
    Run("noise",0.32f,600.0f,HPCAL_LIGHT_ON,40000U);
    assert(s_hpcal.status==HPCAL_COMPLETE&&s_hpcal.fitted_mask==3U);
    startup_cal_context_t c=Context();
    assert(HpCal_Commit(&c,true)&&s_hpcal.valid==1U);
    hpcal_result_t old=s_hpcal.forward;
    ++c.power_generation;HpCal_Service(80000U,&c,true);assert(!s_hpcal.valid);
    assert(s_hpcal.forward.tau_us==old.tau_us); /* 历史保留 */
    /* 多极点但整体质量合格：早/晚段差异保留，不再默认否决整对τ。 */
    Begin();Run("double",0.2f,400.0f,HPCAL_LIGHT_OFF,0U);
    assert(s_hpcal.status==HPCAL_COMPLETE);
    hpcal_result_t shaped=s_hpcal.reverse;
    assert(fabsf((float)shaped.tau_early_us-(float)shaped.tau_us)>(float)shaped.tau_us*0.25f ||
           fabsf((float)shaped.tau_late_us-(float)shaped.tau_us)>(float)shaped.tau_us*0.25f);
    Run("flat_peak",0.06f,1000.0f,HPCAL_LIGHT_ON,40000U);
    assert(s_hpcal.status==HPCAL_COMPLETE&&s_hpcal.fitted_mask==3U);
    c=Context();assert(HpCal_Commit(&c,true));
    hpcal_result_t flat_peak=s_hpcal.forward;
    assert((double)flat_peak.baseline_q16/65536.0+0.8*fabs((double)flat_peak.amplitude_q16/65536.0)>
           (double)flat_peak.maximum); /* 旧外推幅度的80%根本未到达；实测峰谷仍能获得交叉点。 */
    Begin();Run("flat_peak_offset",0.06f,-128.0f,HPCAL_LIGHT_OFF,0U);
    assert(s_hpcal.status==HPCAL_COMPLETE&&s_hpcal.fitted_mask==2U&&!s_hpcal.valid);
    assert(s_hpcal.reverse.baseline_q16>3000U*65536U);
    assert(abs((int)s_hpcal.reverse.tau_early_us-(int)flat_peak.tau_early_us)<(int)flat_peak.tau_early_us/10);
    assert(abs((int)s_hpcal.reverse.tau_late_us-(int)flat_peak.tau_late_us)<(int)flat_peak.tau_late_us/10);
    Begin();Run("delayed_peak",0.06f,400.0f,HPCAL_LIGHT_OFF,0U);
    assert(s_hpcal.status==HPCAL_COMPLETE&&s_hpcal.reverse.tau_early_us>0U);
    Run("delayed_peak",0.06f,-400.0f,HPCAL_LIGHT_ON,40000U);
    c=Context();assert(HpCal_Commit(&c,true));
    s_hpcal_config.tau_spread_percent=25U;
    Begin();Run("double",0.2f,400.0f,HPCAL_LIGHT_ON,0U);
    assert(s_hpcal.status==HPCAL_FAILED&&s_hpcal.reason==HPCAL_REASON_MODEL);
    s_hpcal_config.tau_spread_percent=0U;
    const char *bad[]={"clipping","constant","drift","ring","gap","duplicate","segment","config"};
    for(uint32_t i=0U;i<sizeof(bad)/sizeof(bad[0]);++i) {
        Begin();Run(bad[i],0.2f,400.0f,HPCAL_LIGHT_ON,0U);
        if(s_hpcal.status==HPCAL_COMPLETE)fprintf(stderr,"incorrectly accepted %s\n",bad[i]);
        assert(s_hpcal.status==HPCAL_FAILED||s_hpcal.status==HPCAL_CANCELLED);
        assert(!s_hpcal.valid&&!HpCal_Commit(&c,true));
    }
    Begin();Run("weak",0.2f,5.0f,HPCAL_LIGHT_ON,0U);
    assert(s_hpcal.reason==HPCAL_REASON_NO_RESPONSE);
    Begin();Run("slow",8.0f,400.0f,HPCAL_LIGHT_ON,0U);
    assert(s_hpcal.status==HPCAL_FAILED);
    Begin();
    startup_cal_result_t pre=Pre(HPCAL_LIGHT_OFF);
    assert(!HpCal_StartDirection(HPCAL_LIGHT_OFF,10U,100U,&pre,0U));
    assert(s_hpcal.reason==HPCAL_REASON_EDGE);
    Begin();assert(HpCal_StartDirection(HPCAL_LIGHT_OFF,10U,11U,&pre,UINT32_MAX-1U));
    c=Context();HpCal_Service(31000U,&c,true);assert(s_hpcal.reason==HPCAL_REASON_TIMEOUT);
    Begin();assert(HpCal_StartDirection(HPCAL_LIGHT_OFF,10U,11U,&pre,0U));
    HpCal_Cancel(HPCAL_REASON_CANCELLED);assert(s_hpcal.status==HPCAL_CANCELLED&&!s_hpcal.valid);
    hpcal_config_t invalid=s_hpcal_config;invalid.tau_max_us=6000000U;
    assert(!HpCal_ValidateConfig(&invalid));
    invalid=s_hpcal_config;invalid.tau_spread_percent=5U;assert(!HpCal_ValidateConfig(&invalid));
    invalid.tau_spread_percent=10U;assert(HpCal_ValidateConfig(&invalid));
    invalid.tau_spread_percent=40U;assert(HpCal_ValidateConfig(&invalid));
    invalid.tau_spread_percent=41U;assert(!HpCal_ValidateConfig(&invalid));
    puts("PASS: highpass positive/negative, measured extrema crossing, asymmetric decay, isolated jobs/directions, optional strict shape, noise, 12ms..4.5s, quality rejection, continuity and Q31");
    return 0;
}
