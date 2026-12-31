#include "mock_runtime.h"
#include "main_app.h"
#include "adc_stream.h"
#include "analog_out.h"
#include "can_raw.h"
#include "emitter_pwm.h"
#include "power_monitor.h"
#include "sample_clock.h"
#include "startup_cal.h"
#include "startup_config.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void WaitStage(app_startup_stage_t stage,uint32_t milliseconds)
{
    uint32_t started=HAL_GetTick();
    if(stage==APP_START_READY)milliseconds+=120000U;
    while(HAL_GetTick()-started<milliseconds) {
        Mock_AppStep(s_app.startup_stage>=APP_START_HP_OFF?100U:5U);
        if (s_app.startup_stage==(uint32_t)stage) return;
    }
    fprintf(stderr,"wanted stage %u got %u ADCstate=%u ADCstage=%u cal=%u diag=%u VDDA=%u ref=%u pending=%u faults=%x\n",
        (unsigned)stage,(unsigned)s_app.startup_stage,(unsigned)s_app.state,(unsigned)s_adc.startup_stage,
        (unsigned)s_cal.status,(unsigned)s_app.diag_result,(unsigned)s_app.vdda_mv,(unsigned)s_app.reference_mv,
        (unsigned)s_app.pending_mask,(unsigned)s_app.faults);
    assert(false);
}
static void Command(uint32_t command,uint32_t arg0,uint32_t arg1)
{
    s_app.arg0=arg0;s_app.arg1=arg1;s_app.command=command;Mock_AppStep(5U);
}
int main(int argc,char **argv)
{
    const char *scenario=argc>1?argv[1]:"offline";
    bool saturated=strcmp(scenario,"clipping_timeout")==0;
    bool badref=strcmp(scenario,"reference_timeout")==0;
    bool badcommon=strcmp(scenario,"common_mode_timeout")==0;
    bool lowcommon=strcmp(scenario,"common_mode_low")==0;
    bool clocklate=strcmp(scenario,"clock_late")==0;
    bool powerlate=strcmp(scenario,"power_late")==0;
    bool factorybad=strcmp(scenario,"factory_invalid")==0;
    bool weak=strcmp(scenario,"vdda_ramp")==0;
    bool drop=strcmp(scenario,"boot_drop")==0;
    bool rate=strcmp(scenario,"boot_rate")==0;
    uint32_t i;
    Mock_Init();
    if(strcmp(scenario,"pvm_snapshot")==0) PWR->SR2=0x8100U;
    if(strcmp(scenario,"filter_failure")==0) mock.filter_fails=true;
    if(strcmp(scenario,"notify_failure")==0) { mock.notify_fails=true;mock.can_release=true; }
    if(strcmp(scenario,"can_mx_failure")==0) s_board.failed_mask=1UL<<BOARD_BOOT_CAN;
    if(strcmp(scenario,"optional_faults")==0) mock.config_faults=BOARD_CONFIG_CAN|BOARD_CONFIG_PWM|BOARD_CONFIG_PULSE_DMA;
    if(strcmp(scenario,"wrap")==0) Mock_SetTime(((uint64_t)UINT32_MAX-900U)*1000U);
    if(factorybad) mock.factory_vref=0U;
    if(powerlate) PWR->SR2=PWR_SR2_PVDO|PWR_SR2_PVMO4;
    if(clocklate) mock.clock_present=false;
    if(weak) mock.vref_code=1875U; /* 2.4V，PVM最小条件不代表3.3V稳定。 */
    if(saturated) mock.stream_code=mock.tia_code=4095U;
    if(badcommon) mock.tia_code=2600U; /* 引脚不削顶，但共模已经越过VDDA/2+180mV。 */
    if(lowcommon) mock.tia_code=1490U;
    if(badref) mock.reference_code=1500U;
    if(strcmp(scenario,"low_noise")==0) mock.alternating=true;
    if(strcmp(scenario,"unused_ch8")==0) mock.follower_code=4095U;
    App_Init();
    assert(mock.dma_starts==0U&&mock.opamp_starts==0U&&mock.dac_starts==0U&&mock.emitter_pin_low);
    Mock_AppFor(2000U);assert(mock.adc_inits==0U);
    if(strcmp(scenario,"early_diagnostic")==0) {
        WaitStage(APP_START_SUPPLY,50U);Mock_AppFor(3000U);
        Command(2U,ADC_DIAGNOSTIC_VREFINT,0U);assert(s_app.command_result==BOARD_OK);
        Mock_AppFor(1000000U);
        WaitStage(APP_START_RAW,2000U);
        assert(AdcStream_IsRunning()&&s_cal.valid==0U);
        Mock_AppFor(100000U);
        assert(s_cal.valid==0U); /* 启动被维护干预后不再默认确认空管。 */
        puts("PASS: explicit diagnostic before streaming resumes necessary startup without false empty confirmation");
        return 0;
    }
    if(powerlate) {
        Mock_AppFor(2100000U);
        assert(s_power.timeouts==1U&&mock.adc_inits==0U&&(s_app.local_faults&(1UL<<21))!=0U);
        PWR->SR2=0U;
    }
    if(factorybad||weak) {
        Mock_AppFor(2100000U);
        assert(s_app.startup_stage==APP_START_SUPPLY&&mock.dma_starts==0U&&mock.opamp_starts==0U);
        assert(s_adc.calibrations==2U&&AdcStream_IsCoreReady());
        assert(s_power.timeouts==1U&&(s_app.local_faults&(1UL<<21))!=0U);
        mock.factory_vref=1500U;mock.vref_code=1364U;
    }
    if(saturated||badref||badcommon||lowcommon) {
        WaitStage(APP_START_ANALOG,1000U);
        s_startup_config.task_timeout_ms=5000U; /* 当前任务使用已锁定的30秒配置。 */
        assert(s_app.analog_ready==0U&&mock.dma_starts==0U);
        Mock_AppFor(30300000U);
        WaitStage(APP_START_RAW,1000U);
        assert(s_cal.status==STARTUP_CAL_FAILED&&s_cal.reason==STARTUP_CAL_REASON_TIMEOUT);
        assert(s_app.dark_cal_valid==0U&&s_app.analog_ready==0U&&AdcStream_IsRunning());
        assert((s_app.local_faults&(1UL<<22))!=0U&&mock.dac_starts==1U);
        if(badcommon) assert(s_app.common_mode_ok==0U&&s_app.common_mode_mv>1829U);
        if(lowcommon) assert(s_app.common_mode_ok==0U&&s_app.common_mode_mv<1469U);
        printf("PASS: %s times out without false calibration; raw stream preserved\n",scenario);
        return 0;
    }
    if(clocklate) {
        WaitStage(APP_START_CLOCK,1500U);
        Mock_AppFor(1100000U);
        assert(s_adc.calibrations==4U&&s_clock.timeouts==1U&&mock.dma_starts==0U);
        assert(s_app.vdda_mv==3299U&&s_app.analog_ready==1U);
        mock.clock_present=true;
    }
    if(drop||rate) {
        WaitStage(APP_START_SELFTEST,2000U);Mock_AppStep(5U);
        if(drop) ++s_adc.read_dropped;
        if(rate) mock.clock_hz=50000U;
        Mock_AppFor(21000U);
        assert(s_app.boot_status==2U&&s_app.startup_stage==APP_START_FAULT&&s_cal.valid==0U);
        assert((s_app.local_faults&(1UL<<20))!=0U);
        printf("PASS: application rejects %s in actual sample selftest\n",scenario);
        return 0;
    }
    WaitStage(APP_START_DARK_READY,3000U);
    assert(s_adc.calibrations==4U&&s_adc.calibrations_single==2U&&s_adc.calibrations_differential==2U&&mock.dma_starts==1U);
    assert(s_app.common_mode_ok==1U&&s_app.diag_diff5==2048U&&s_app.diag_diff_uv==0);
    assert(s_app.analog_check_faults == 0U);
    assert(s_app.diag_valid_mask==ADC_DIAGNOSTIC_FRONTEND);
    assert(mock.init_first_us%1000000U<200000U); /* 没有全局2秒空等。 */
    assert(s_app.hardware_ready==1U&&s_app.analog_ready==1U&&s_app.dark_cal_valid==1U&&s_app.measurement_ready==0U);
    assert(mock.dac_starts==1U&&mock.opamp_starts==1U&&mock.emitter_pin_low);
    if(!mock.can_release) assert(s_app.communication_ready==0U);
    {
        startup_cal_result_t r;
        assert(StartupCal_GetResult(&r)&&r.count>=100000U&&r.context.source==1U);
        assert(r.context.channel==5U&&r.context.differential==1U&&r.context.zero_code==2048U);
        assert(r.baseline_q16==(2048UL<<16)+(mock.alternating?32768U:0U));
        if(mock.alternating) assert(r.variance_q16==16384U&&r.rms_q8==128U);
    }
    if ((mock.config_faults & BOARD_CONFIG_PWM) != 0U) {
        WaitStage(APP_START_FAULT,1000U);
        assert(s_emitter.enabled==0U&&s_app.light_cal_valid==0U&&(s_app.local_faults&APP_FAULT_EMITTER)!=0U);
        puts("PASS: optional CAN/pulse faults isolate local startup; PWM fault prevents automatic illumination");
        return 0;
    }
    WaitStage(APP_START_READY,3000U);
    assert(s_app.dark_cal_done==1U&&s_app.dark_cal_valid==0U&&s_app.light_cal_valid==1U);
    assert(EmitterPwm_IsEnabled()&&s_emitter.high_us==s_emitter.period_us&&s_adc.segment==2U);
    {
        startup_cal_result_t dark,light;
        assert(StartupCal_GetResultForPhase(STARTUP_CAL_DARK,&dark));
        assert(StartupCal_GetResultForPhase(STARTUP_CAL_LIGHT,&light));
        assert(dark.context.emitter_enabled==0U&&light.context.emitter_enabled==1U);
        assert(dark.context.phase==STARTUP_CAL_DARK&&light.context.phase==STARTUP_CAL_LIGHT);
        assert(light.baseline_q16==(2080UL<<16)+(mock.alternating?32768U:0U));
        assert(light.context.segment!=dark.context.segment); /* 开机仅静态标定，暗/有光切段。 */
        assert(s_app.highpass_cal_valid==0U);
    }
    /* 两阶段完成后不会再自动切换通道打断采样。 */
    { uint32_t segment=s_adc.segment; Mock_AppFor(200000U); assert(s_adc.segment==segment&&s_adc.calibrations==4U); }
    if(strcmp(scenario,"offline")==0) {
        Mock_AppFor(31000000U);
        assert(s_app.startup_stage==APP_START_READY&&s_cal.valid==1U); /* 30s限制只属于活动任务。 */
    }
    Command(2U,ADC_DIAGNOSTIC_ALL,0U);
    assert(s_app.command_result==BOARD_OK&&s_cal.valid==0U);
    WaitStage(APP_START_RAW,1000U);
    Mock_AppFor(100000U);
    assert(AdcStream_IsRunning()&&s_app.boot_status==1U&&s_cal.valid==0U&&s_adc.calibrations==4U);
    assert(s_app.diag_valid_mask==ADC_DIAGNOSTIC_ALL&&s_app.diag_ch5==2048U&&s_app.diag_ch6==2048U);
    {
        uint32_t calibrations=s_adc.calibrations;
        mock.tia_code=2052U;
        Command(2U,ADC_DIAGNOSTIC_DIFF5|ADC_DIAGNOSTIC_VREFINT,0U);Mock_AppFor(100000U);
        assert(s_app.diag_diff5==2046U&&s_app.diag_diff_uv==-3221);
        assert(s_app.diag_valid_mask==(ADC_DIAGNOSTIC_DIFF5|ADC_DIAGNOSTIC_VREFINT));
        Command(2U,ADC_DIAGNOSTIC_SINGLE_ENDED,0U);Mock_AppFor(100000U);
        assert(s_app.diag_valid_mask==15U&&s_app.diag_ch6==2052U&&s_app.diag_diff5==2046U);
        assert(s_adc.calibrations==calibrations&&mock.single_diff==ADC_DIFFERENTIAL_ENDED);
        mock.tia_code=2048U;
        Command(2U,ADC_DIAGNOSTIC_ALL,0U);Mock_AppFor(100000U);
    }
    {
        uint32_t diag_ms=s_app.diag_ms;
        Command(2U,ADC_DIAGNOSTIC_VREFINT,0U);Mock_AppFor(100000U);
        assert(s_app.diag_valid_mask==ADC_DIAGNOSTIC_VREFINT&&s_app.diag_requested_mask==ADC_DIAGNOSTIC_VREFINT);
        assert(s_app.diag_ch5==2048U&&s_app.diag_ch6==2048U);
        assert(s_app.diag_ms>diag_ms); /* 未测通道保留上次有效值和各自时间戳。 */
    }
    Command(13U,0U,0U);assert(s_app.command_result==BOARD_INVALID);
    Command(13U,1U,0U);assert(s_app.command_result==BOARD_OK);
    WaitStage(APP_START_DARK_READY,3000U);
    WaitStage(APP_START_READY,3000U);
    assert(s_cal.valid==1U&&s_app.light_cal_valid==1U&&s_app.calibration_source==2U);
    Command(4U,1000U,200U);
    Command(5U,0U,0U);
    if((mock.config_faults&BOARD_CONFIG_PWM)==0U) {
        assert(s_app.command_result==BOARD_OK&&s_emitter.enabled==1U&&s_cal.valid==0U);
        Mock_AppFor(100000U);
        assert(s_emitter.enabled==1U&&!mock.emitter_pin_low); /* 标定失效不能反向关闭显式发射。 */
        Command(6U,0U,0U);assert(mock.emitter_pin_low);
    }
    Command(9U,0U,0U);Mock_AppFor(1000U);
    assert(s_app.startup_stage==APP_START_STOPPED&&s_cal.valid==0U);
    Command(10U,0U,0U);WaitStage(APP_START_RAW,200U);
    assert(AdcStream_IsRunning());
    Command(13U,1U,0U);Mock_AppFor(10000U);Command(14U,0U,0U);
    WaitStage(APP_START_RAW,1500U);assert(s_cal.valid==0U);
    /* 电源掉落立即废弃旧结果，恢复后不能再假设空管自动重标定。 */
    PWR->SR2=PWR_SR2_PVDO;Mock_AppFor(100U);
    assert(s_app.hardware_ready==0U&&s_cal.valid==0U&&mock.emitter_pin_low);
    PWR->SR2=0U;
    WaitStage(APP_START_RAW,2000U);
    assert(s_cal.valid==0U&&AdcStream_IsRunning()&&mock.dac_starts==1U);
    for(i=0U;i<4U;++i) Mock_AppStep(5U);
    printf("PASS: %s real application/ADC/CAN/power/calibration integration, maintenance, controls and power recovery\n",scenario);
    return 0;
}
