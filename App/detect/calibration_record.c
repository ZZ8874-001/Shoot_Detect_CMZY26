#include "calibration_record.h"
#include <stddef.h>

static bool Record_Sampling(const startup_cal_context_t *c)
{
    return c->sample_hz==100000U&&c->channel==5U&&c->differential==1U&&c->zero_code==2048U&&
        c->resolution_bits==12U&&c->oversampling_ratio==4U&&c->oversampling_shift==2U&&
        c->sample_cycles_x10==125U&&c->vdda_mv>=3000U&&c->vdda_mv<=3600U;
}
bool CalRecord_Validate(const calibration_record_t *r)
{
    if(r==NULL||(r->schema!=CAL_RECORD_SCHEMA_LEGACY&&r->schema!=CAL_RECORD_SCHEMA_CURRENT)||
       r->size!=sizeof(*r)||r->sample_hz!=100000U||r->channel!=5U||
       r->forward.job_id==0U||r->forward.job_id!=r->reverse.job_id||
       r->dark.context.phase!=STARTUP_CAL_DARK||r->light.context.phase!=STARTUP_CAL_LIGHT||
       r->dark.count<100000U||r->light.count<100000U||
       !Record_Sampling(&r->dark.context)||!Record_Sampling(&r->light.context))return false;
    for(uint32_t i=0U;i<2U;++i) {
        const hpcal_result_t *p=i==0U?&r->forward:&r->reverse;
        if((r->schema==CAL_RECORD_SCHEMA_LEGACY&&p->config.tau_spread_percent==0U)||
           (r->schema==CAL_RECORD_SCHEMA_CURRENT&&(p->tau_early_us==0U||p->tau_late_us==0U)))return false;
        if(p->direction!=i||p->reason!=0U||!Record_Sampling(&p->context)||
           !HpCal_ValidateConfig(&p->config)||p->r2_ppm<HPCAL_MIN_R2_PPM||p->r2_ppm>1000000U||
           p->tau_us<p->config.tau_min_us||p->tau_us>p->config.tau_max_us||p->samples<100000U||
           p->minimum<32U||p->maximum>4063U||p->minimum>p->maximum||
           p->one_minus_alpha_q31==0U||p->alpha_q31>UINT32_C(0x80000000)||
           p->one_minus_alpha_q31!=UINT32_C(0x80000000)-p->alpha_q31)return false;
    }
    return true;
}
static uint32_t Record_Distance(uint32_t a,uint32_t b){return a>b?a-b:b-a;}
bool CalRecord_Matches(const calibration_record_t *r,const startup_cal_context_t *c)
{
    return CalRecord_Validate(r)&&c!=NULL&&Record_Sampling(c)&&c->phase==STARTUP_CAL_LIGHT&&
        c->emitter_enabled==1U&&c->emitter_period_us!=0U&&c->emitter_high_us==c->emitter_period_us&&
        Record_Distance(r->light.context.vdda_mv,c->vdda_mv)<=10U&&
        Record_Distance(r->light.context.reference_mv,c->reference_mv)<=5U;
}
