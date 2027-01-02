#include "mock_runtime.h"
#include "mock_flash.h"
#include "main_app.h"
#include "highpass_cal.h"
#include "adc_stream.h"
#include "analog_out.h"
#include "emitter_pwm.h"
#include "power_monitor.h"
#include "cal_store.h"
#include "calibration_record.h"
#include "gate_package.h"
#include "cal_control.h"
#include "cal_record_fixture.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void Wait(app_startup_stage_t stage,uint32_t ms)
{
    uint32_t started=HAL_GetTick();
    while(HAL_GetTick()-started<ms) {
        Mock_AppStep(s_app.startup_stage>=APP_START_HP_OFF?100U:5U);
        if(s_app.startup_stage==(uint32_t)stage)return;
    }
    fprintf(stderr,"wanted=%u got=%u hp=%u/%u mask=%u static=%u/%u faults=%x store=%u/%u\n",stage,
        (unsigned)s_app.startup_stage,(unsigned)s_hpcal.status,(unsigned)s_hpcal.reason,
        (unsigned)s_hpcal.fitted_mask,(unsigned)s_cal.status,(unsigned)s_cal.reason,(unsigned)s_app.faults,
        (unsigned)s_store.state,(unsigned)s_store.reason);
    assert(false);
}
static void Command(uint32_t command,uint32_t arg0,board_result_t expected)
{
    s_app.arg0=arg0;s_app.command=command;Mock_AppStep(100U);
    assert(s_app.command_result==(uint32_t)expected);
}
static can_raw_frame_t StartFrame(uint16_t seq)
{
    can_raw_frame_t f={.id=CAL_CONTROL_REQUEST_ID,.dlc=8U,.data={2U,CAL_CONTROL_START,0U,0U,0U,0U,0U,1U}};
    f.data[2]=(uint8_t)(seq>>8U);f.data[3]=(uint8_t)seq;return f;
}
int main(int argc,char **argv)
{
    const char *kind=argc>1?argv[1]:"normal";
    Mock_Init();
    if(strcmp(kind,"boot_load")==0||strcmp(kind,"boot_load_legacy")==0) {
        calibration_record_t r=Test_Record();
        if(strcmp(kind,"boot_load_legacy")==0) {
            r.schema=CAL_RECORD_SCHEMA_LEGACY;
            r.forward.config.tau_spread_percent=r.reverse.config.tau_spread_percent=25U;
        }
        CalStore_Init();assert(CalStore_Request(&r,sizeof(r)));
        for(uint32_t i=0U;i<1000U&&s_store.state!=CAL_STORE_DONE;++i)CalStore_Service(true);
        assert(s_store.state==CAL_STORE_DONE);App_Init();
        assert(s_app.stored_record_valid&&!s_app.stored_record_applied&&!s_hpcal.valid);
        Wait(APP_START_READY,8000U);
        assert(s_cal.valid&&s_app.stored_record_applied&&s_hpcal.valid&&s_hpcal.loaded_from_flash);
        assert(s_hpcal.forward.context.segment==2U&&s_hpcal.forward.tau_us==50000U);
        assert(s_adc.calibrations==4U&&s_app.light_cal_valid&&!s_app.calibration_active);
        uint32_t dma_starts=mock.dma_starts, segment=s_adc.segment;
        assert(s_store.state==CAL_STORE_IDLE&&s_store.saves==0U);
        Command(APP_CMD_SAVE_CAL,1U,BOARD_OK);
        assert(s_store.state==CAL_STORE_DONE&&s_store.saves==0U);
        assert(mock.dma_starts==dma_starts&&s_adc.segment==segment&&s_hpcal.valid);
        goto passed;
    }
    App_Init();
    uint32_t job=0U;
    assert(App_HighpassRequest(true,1U,&job)==BOARD_NOT_READY&&s_hpcal.job_id==0U);
    can_raw_frame_t request=StartFrame(1U);
    assert(CalControl_OnCan(&request)&&s_hpcal.job_id==0U);
    Command(APP_CMD_APPLY_CONFIG,1U,BOARD_BUSY);
    Wait(APP_START_READY,8000U);
    assert(!s_hpcal.valid&&s_hpcal.job_id==0U&&s_hpcal.status==HPCAL_IDLE);
    assert(s_app.pending_mask==0U&&s_app.ready_mask==0x3FFU&&s_app.local_faults==0U);
    assert(EmitterPwm_IsEnabled()&&s_app.light_cal_valid&&s_adc.segment==2U);
    if(strcmp(kind,"raw")==0) {
        Command(APP_CMD_EMITTER_ENABLE,0U,BOARD_OK);
        assert(s_app.startup_stage==APP_START_RAW&&!s_cal.valid);
    }
    uint32_t segment=s_adc.segment, starts=mock.dma_starts, calibrations=s_adc.calibrations;
    Command(APP_CMD_HIGHPASS_CAL,0U,BOARD_INVALID);
    request=StartFrame(2U);
    assert(CalControl_OnCan(&request)&&s_app.startup_stage==APP_START_HP_PRECHECK&&s_hpcal.job_id==1U);
    assert(CalControl_OnCan(&request)&&s_hpcal.job_id==1U&&s_control.duplicates==1U);
    assert(App_HighpassRequest(true,1U,&job)==BOARD_BUSY);
    Wait(APP_START_HP_OFF,2000U);Mock_AppStep(100U);
    assert(!EmitterPwm_IsEnabled()&&s_app.calibration_active);
    if(strcmp(kind,"no_response")==0)mock.hp_no_response=true;
    if(strcmp(kind,"clipping")==0)mock.hp_clipping=true;
    if(strcmp(kind,"cancel_off")==0||strcmp(kind,"manual_enable")==0||strcmp(kind,"manual_config")==0||
       strcmp(kind,"drop")==0||strcmp(kind,"power")==0) {
        if(strcmp(kind,"manual_enable")==0)Command(APP_CMD_EMITTER_ENABLE,0U,BOARD_OK);
        else if(strcmp(kind,"manual_config")==0) {s_app.arg1=200U;Command(APP_CMD_EMITTER_CONFIG,1000U,BOARD_OK);}
        else if(strcmp(kind,"drop")==0) {++s_adc.read_dropped;Mock_AppStep(100U);}
        else if(strcmp(kind,"power")==0) {
            PWR->SR2=PWR_SR2_PVDO;Mock_AppFor(100U);assert(!EmitterPwm_IsEnabled()&&!s_hpcal.valid);
            PWR->SR2=0U;Wait(APP_START_RAW,3000U);
        } else Command(APP_CMD_CANCEL_CAL,0U,BOARD_OK);
        assert(s_app.startup_stage==APP_START_RAW&&!s_hpcal.valid&&!s_cal.valid&&!s_app.calibration_active);
        Mock_AppFor(20000U);
        assert(EmitterPwm_IsEnabled()==(strcmp(kind,"manual_enable")==0));goto passed;
    }
    if(strcmp(kind,"clock_loss")==0) {
        mock.clock_present=false;Wait(APP_START_FAULT,100U);assert(!s_hpcal.valid&&!EmitterPwm_IsEnabled());goto passed;
    }
    if(strcmp(kind,"cancel_fit")==0) {
        uint32_t started=HAL_GetTick();
        while(s_hpcal.status!=HPCAL_FITTING&&HAL_GetTick()-started<32000U)Mock_AppStep(100U);
        assert(s_hpcal.status==HPCAL_FITTING);
        Command(APP_CMD_CANCEL_CAL,0U,BOARD_OK);assert(!EmitterPwm_IsEnabled()&&!s_hpcal.valid);goto passed;
    }
    Wait(APP_START_HP_DARK_SETTLE,40000U);mock.hp_clipping=false;
    if(strcmp(kind,"cancel_dark")==0) {Command(APP_CMD_CANCEL_CAL,0U,BOARD_OK);assert(!s_hpcal.valid);goto passed;}
    Wait(APP_START_HP_ON,3000U);Mock_AppStep(100U);
    if(strcmp(kind,"cancel_on")==0) {Command(APP_CMD_CANCEL_CAL,0U,BOARD_OK);assert(!EmitterPwm_IsEnabled());goto passed;}
    if(strcmp(kind,"output_loss")==0) {
        CLEAR_BIT(TIM16->BDTR,TIM_BDTR_MOE);Wait(APP_START_FAULT,100U);assert(!s_hpcal.valid);goto passed;
    }
    Wait(APP_START_HP_LIGHT_SETTLE,40000U);
    if(strcmp(kind,"cancel_light")==0) {Command(APP_CMD_CANCEL_CAL,0U,BOARD_OK);assert(!s_hpcal.valid);goto passed;}
    if(strcmp(kind,"final_baseline")==0) {
        mock.illuminated_stream_code=4095U;Wait(APP_START_RAW,31000U);
        assert(!s_hpcal.valid&&!s_app.light_cal_valid&&!EmitterPwm_IsEnabled());goto passed;
    }
    Wait(strcmp(kind,"raw")==0?APP_START_RAW:APP_START_READY,3000U);
    assert(EmitterPwm_IsEnabled()&&s_emitter.high_us==s_emitter.period_us&&s_app.light_cal_valid);
    assert(s_adc.segment==segment&&mock.dma_starts==starts&&s_adc.calibrations==calibrations&&mock.dac_starts==1U);
    assert(!s_app.calibration_active&&s_app.measurement_ready==0U);
    if(strcmp(kind,"no_response")==0||strcmp(kind,"clipping")==0) {
        assert(!s_hpcal.valid&&(s_app.local_faults&APP_FAULT_HIGHPASS));
        assert(s_hpcal.reverse.reason==(strcmp(kind,"clipping")==0?HPCAL_REASON_CLIPPING:HPCAL_REASON_NO_RESPONSE));
    } else {
        assert(s_hpcal.valid&&s_app.local_faults==0U);
        assert(abs((int)s_hpcal.forward.tau_us-120000)<3000);
        assert(abs((int)s_hpcal.reverse.tau_us-80000)<2000);
        if(strncmp(kind,"save",4U)==0||strcmp(kind,"cancel_save")==0) {
            calibration_record_t saved;
            if(strcmp(kind,"save_failure")==0)MockFlash_FailNext();
            Command(APP_CMD_SAVE_CAL,0U,BOARD_INVALID);
            Command(APP_CMD_SAVE_CAL,1U,BOARD_OK);
            assert(s_app.calibration_active&&!s_app.highpass_cal_valid);
            if(strcmp(kind,"cancel_save")==0) {
                Command(APP_CMD_CANCEL_CAL,0U,BOARD_OK);assert(!EmitterPwm_IsEnabled()&&!s_app.calibration_active);
                goto passed;
            }
            Wait(APP_START_READY,8000U);
            assert(s_adc.segment==segment+2U&&mock.dma_starts==starts+2U&&s_adc.calibrations==calibrations+2U);
            assert(s_adc.read_dropped==0U&&s_adc.overruns==0U&&s_adc.dma_errors==0U&&s_adc.clock_errors==0U);
            if(strcmp(kind,"save_failure")==0)assert(s_store.state==CAL_STORE_FAILED&&!s_hpcal.valid);
            else {
                assert(s_store.state==CAL_STORE_DONE&&s_store.sequence==1U&&s_app.stored_record_valid);
                assert(s_app.stored_record_applied&&s_hpcal.valid&&s_hpcal.loaded_from_flash);
                gate_package_t saved_package;uint32_t saved_length=0U;
                CalStore_Init();assert(CalStore_LoadPayload(&saved_package,sizeof(saved_package),&saved_length,NULL));
                assert(saved_length==sizeof(saved_package)&&GatePackage_Validate(&saved_package)&&
                       (saved_package.flags&GATE_PACKAGE_FLAGS_OPTICAL)!=0U&&
                       (saved_package.flags&GATE_PACKAGE_FLAGS_PROFILE)!=0U);
                saved=saved_package.optical;assert(CalRecord_Validate(&saved));
                assert(saved.schema==CAL_RECORD_SCHEMA_CURRENT&&saved.forward.config.tau_spread_percent==0U);
                assert(saved.forward.tau_us>117000U&&saved.forward.tau_us<123000U);
            }
        } else if(strcmp(kind,"normal")==0) {
            s_hpcal_config.tau_max_us=6000000U;
            Command(APP_CMD_HIGHPASS_CAL,1U,BOARD_INVALID);assert(s_hpcal.valid);
            s_hpcal_config.tau_max_us=5000000U;
            Command(APP_CMD_DIAGNOSTIC,ADC_DIAGNOSTIC_VREFINT,BOARD_OK);Wait(APP_START_RAW,1000U);
            assert(!s_hpcal.valid&&!s_cal.valid&&!EmitterPwm_IsEnabled());
        }
    }
passed:
    printf("PASS: manual step calibration %s, initialization exclusion, continuous DMA, optional readiness and persistence boundaries\n",kind);
    return 0;
}
