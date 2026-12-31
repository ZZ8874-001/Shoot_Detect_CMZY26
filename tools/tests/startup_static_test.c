#include "mock_runtime.h"
#include "main_app.h"
#include "adc_stream.h"
#include "analog_out.h"
#include "emitter_pwm.h"
#include "power_monitor.h"
#include "startup_cal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

void HAL_ADC_ErrorCallback(ADC_HandleTypeDef *adc);

static void Wait(app_startup_stage_t stage, uint32_t ms)
{
    uint32_t started=HAL_GetTick();
    if(stage==APP_START_READY)ms+=120000U;
    while(HAL_GetTick()-started<ms) {
        Mock_AppStep(s_app.startup_stage>=APP_START_HP_OFF?100U:5U);
        if (s_app.startup_stage==(uint32_t)stage)return;
    }
    fprintf(stderr,"wanted %u got %u phase=%u faults=%x cal=%u/%u emitter=%u ADC=%u\n",
        (unsigned)stage,(unsigned)s_app.startup_stage,(unsigned)s_app.calibration_phase,
        (unsigned)s_app.faults,(unsigned)s_cal.status,(unsigned)s_cal.reason,
        (unsigned)s_emitter.enabled,(unsigned)AdcStream_State());
    assert(false);
}

static void Command(uint32_t command,uint32_t arg0,uint32_t arg1)
{
    s_app.arg0=arg0;s_app.arg1=arg1;s_app.command=command;Mock_AppStep(5U);
    assert(s_app.command_result==BOARD_OK);
}

int main(int argc,char **argv)
{
    const char *scenario=argc>1?argv[1]:"normal";
    startup_cal_result_t dark,light;
    uint32_t low_calls,segment,calibrations,dark_dma_starts;
    Mock_Init();
    App_Init();
    if(strcmp(scenario,"dac_delay")==0 || strcmp(scenario,"dac_failure")==0 ||
       strcmp(scenario,"opamp_failure")==0) {
        Wait(APP_START_FRONTEND,1000U);
        if(strcmp(scenario,"opamp_failure")==0) {
            mock.opamp_fails=true;Wait(APP_START_FAULT,100U);
            assert(!EmitterPwm_IsEnabled()&&s_cal.valid==0U);
            mock.opamp_fails=false;
            Command(APP_CMD_RECOVER,0U,0U);
            Wait(APP_START_RAW,2000U);
            assert(s_cal.valid==0U&&!EmitterPwm_IsEnabled());
            Command(APP_CMD_APPLY_CONFIG,1U,0U);
        } else if(strcmp(scenario,"dac_failure")==0) {
            mock.dac_fails=true;
            Wait(APP_START_RAW,1000U);
            assert((s_app.local_faults&APP_FAULT_ANALOG)!=0U&&s_cal.valid==0U&&!EmitterPwm_IsEnabled());
            mock.dac_fails=false;
            Command(APP_CMD_APPLY_CONFIG,1U,0U);
        } else {
            mock.dac_ready_us=(uint32_t)mock.microseconds+5000U;
            Mock_AppFor(4000U);
            assert(s_app.startup_stage==APP_START_FRONTEND&&mock.dma_starts==0U&&mock.opamp_starts==1U);
        }
    }
    if(strcmp(scenario,"boot_recover")==0) {
        Wait(APP_START_SELFTEST,2000U);Mock_AppStep(5U);++s_adc.read_dropped;
        Wait(APP_START_FAULT,100U);Mock_AppFor(200U);
        assert(AdcStream_State()==ADC_STREAM_STOPPED);
        Command(APP_CMD_RECOVER,0U,0U);Wait(APP_START_RAW,2000U);
        assert(!EmitterPwm_IsEnabled()&&s_cal.valid==0U&&(s_app.local_faults&APP_FAULT_BOOT_RATE)==0U);
        goto passed;
    }
    Wait(APP_START_DARK_READY,3000U);
    calibrations=s_adc.calibrations;
    dark_dma_starts=mock.dma_starts;
    assert(!EmitterPwm_IsEnabled()&&s_app.dark_cal_valid==1U&&s_app.dark_cal_done==1U);
    assert(StartupCal_GetResultForPhase(STARTUP_CAL_DARK,&dark)&&dark.context.phase==STARTUP_CAL_DARK);
    assert(!StartupCal_GetResultForPhase(STARTUP_CAL_LIGHT,&light));
    if(strcmp(scenario,"cancel_transition")==0) {
        Command(APP_CMD_CANCEL_CAL,0U,0U);Wait(APP_START_RAW,1000U);
        assert(!EmitterPwm_IsEnabled()&&s_app.light_cal_valid==0U);
        goto passed;
    }
    Wait(APP_START_LIGHT_ANALOG,1000U);
    low_calls=mock.emitter_low_calls;
    assert(EmitterPwm_IsEnabled()&&s_emitter.period_us==s_emitter.high_us);
    assert(s_app.dark_cal_valid==0U&&s_app.light_cal_valid==0U&&s_adc.calibrations==calibrations);
    if(strcmp(scenario,"light_common")==0 || strcmp(scenario,"light_saturation")==0) {
        mock.illuminated_tia_code=strcmp(scenario,"light_common")==0?3000U:4095U;
        Mock_AppFor(30300000U);Wait(APP_START_RAW,1000U);
        assert(!EmitterPwm_IsEnabled()&&s_app.light_cal_valid==0U&&s_cal.valid==0U);
        assert(s_app.failure_phase==STARTUP_CAL_LIGHT&&(s_app.local_faults&APP_FAULT_TASK_TIMEOUT)!=0U);
        assert(StartupCal_GetResultForPhase(STARTUP_CAL_DARK,&light));
        assert(light.baseline_q16==dark.baseline_q16&&!StartupCal_GetResultForPhase(STARTUP_CAL_LIGHT,&light));
        goto passed;
    }
    if(strcmp(scenario,"cancel_light_check")==0) {
        Mock_AppFor(100U);Command(APP_CMD_CANCEL_CAL,0U,0U);Wait(APP_START_RAW,1000U);
        assert(!EmitterPwm_IsEnabled()&&s_cal.valid==0U);
        goto passed;
    }
    if(strcmp(scenario,"light_diagnostic_failure")==0) {
        mock.software_conversions=false;Wait(APP_START_FAULT,200U);
        assert(!EmitterPwm_IsEnabled()&&s_cal.valid==0U&&s_app.light_cal_valid==0U);
        goto passed;
    }
    if(strcmp(scenario,"light_clock_late")==0) {
        mock.clock_present=false;Wait(APP_START_CLOCK,1000U);Mock_AppFor(1100000U);
        assert(EmitterPwm_IsEnabled()&&mock.dma_starts==dark_dma_starts&&(s_app.local_faults&APP_FAULT_CLOCK_TIMEOUT)!=0U);
        mock.clock_present=true;
    }
    Wait(APP_START_LIGHT_CAL,2000U);
    assert(mock.emitter_low_calls==low_calls&&mock.illuminated_diagnostic_groups>=5U*32U);
    assert(s_app.analog_ready==1U&&mock.dma_starts==dark_dma_starts+1U&&s_adc.segment==dark.context.segment+1U);
    if(strcmp(scenario,"light_step")==0) {
        Mock_AppFor(550000U);
        mock.illuminated_stream_code=2180U;
        mock.illuminated_tia_code=1784U;
    }
    if(strcmp(scenario,"light_stats_clipping")==0) {
        mock.illuminated_stream_code=4095U;
        Mock_AppFor(30300000U);Wait(APP_START_RAW,1000U);
        assert(!EmitterPwm_IsEnabled()&&s_cal.valid==0U&&s_app.light_cal_valid==0U);
        assert(s_app.failure_phase==STARTUP_CAL_LIGHT&&(s_app.local_faults&APP_FAULT_TASK_TIMEOUT)!=0U);
        goto passed;
    }
    if(strcmp(scenario,"light_power_loss")==0) {
        PWR->SR2=PWR_SR2_PVDO;Mock_AppFor(100U);
        assert(!EmitterPwm_IsEnabled()&&s_cal.valid==0U&&s_app.light_cal_valid==0U);
        PWR->SR2=0U;Wait(APP_START_RAW,2000U);
        assert(!EmitterPwm_IsEnabled()&&s_cal.valid==0U);
        goto passed;
    }
    if(strcmp(scenario,"light_output_loss")==0) {
        CLEAR_BIT(TIM16->BDTR,TIM_BDTR_MOE);Wait(APP_START_FAULT,100U);
        assert((s_app.local_faults&APP_FAULT_EMITTER)!=0U&&!EmitterPwm_IsEnabled()&&s_cal.valid==0U);
        goto passed;
    }
    if(strcmp(scenario,"light_adc_error")==0) {
        hadc1.ErrorCode=HAL_ADC_ERROR_DMA;HAL_ADC_ErrorCallback(&hadc1);Wait(APP_START_FAULT,100U);
        assert(!EmitterPwm_IsEnabled()&&s_cal.valid==0U&&s_adc.fault_reason==ADC_FAULT_IRQ);
        goto passed;
    }
    if(strcmp(scenario,"cancel_light_cal")==0) {
        Command(APP_CMD_EMITTER_DISABLE,0U,0U);Wait(APP_START_RAW,100U);
        assert(!EmitterPwm_IsEnabled()&&s_cal.valid==0U);goto passed;
    }
    Wait(APP_START_READY,4000U);
    assert(s_app.light_cal_valid==1U&&s_app.dark_cal_done==1U&&s_app.measurement_ready==0U);
    assert(StartupCal_GetResultForPhase(STARTUP_CAL_LIGHT,&light));
    assert(light.context.phase==STARTUP_CAL_LIGHT&&light.context.emitter_enabled==1U);
    assert(light.context.emitter_high_us==light.context.emitter_period_us&&light.context.segment!=dark.context.segment);
    assert(light.baseline_q16==(mock.illuminated_stream_code<<16)&&s_app.pending_mask==0U);
    assert(mock.emitter_low_calls==low_calls&&s_adc.calibrations==calibrations);
    assert(s_app.highpass_cal_valid==0U);
    segment=s_adc.segment;Mock_AppFor(100000U);assert(s_adc.segment==segment);
    if(strcmp(scenario,"ready_output_loss")==0) {
        CLEAR_BIT(TIM16->CR1,TIM_CR1_CEN);Wait(APP_START_FAULT,100U);
        assert(!EmitterPwm_IsEnabled()&&s_cal.valid==0U&&s_app.light_cal_valid==0U);
        assert((s_app.local_faults&APP_FAULT_EMITTER)!=0U);
    } else if(strcmp(scenario,"pwm_change")==0) {
        Command(APP_CMD_EMITTER_CONFIG,1000U,200U);Mock_AppFor(10000U);
        assert(s_app.startup_stage==APP_START_RAW&&s_cal.valid==0U&&s_app.light_cal_valid==0U);
        assert(EmitterPwm_IsEnabled()&&s_emitter.high_us==200U);
    } else if(strcmp(scenario,"manual_diagnostic")==0) {
        Command(APP_CMD_DIAGNOSTIC,ADC_DIAGNOSTIC_FRONTEND,0U);Mock_AppFor(100000U);
        Wait(APP_START_RAW,1000U);
        assert(!EmitterPwm_IsEnabled()&&s_cal.valid==0U&&s_adc.segment==segment+1U);
        assert(StartupCal_GetResultForPhase(STARTUP_CAL_LIGHT,&light));
    }
passed:
    printf("PASS: two-phase startup %s, automatic 100%% illumination and independent baseline results\n",scenario);
    return 0;
}
