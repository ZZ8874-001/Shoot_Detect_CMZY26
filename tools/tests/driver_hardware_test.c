#include "mock_runtime.h"
#include "adc_stream.h"
#include "analog_out.h"
#include "emitter_pwm.h"
#include "power_monitor.h"
#include "sample_clock.h"
#include "pulse_out.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t observed;
static uint64_t observed_sum;
static void Observer(const driver_sample_stats_t *stats,void *context)
{
    (void)context; assert(stats->count!=0U&&stats->count<=64U); observed+=stats->count;
    observed_sum+=stats->sum;
}
static void CoreReady(void)
{
    uint32_t i;
    for (i=0U;i<1000U&&!AdcStream_IsCoreReady();++i) Mock_DriverStep(5U);
    Mock_DriverFor(40U);
    assert(AdcStream_IsCoreReady()&&AdcStream_State()==ADC_STREAM_STOPPED);
    assert(mock.dma_starts==0U||SampleClock_IsRunning()==false);
}
static void Probe(void)
{
    uint32_t i;
    assert(SampleClock_ProbeRequest()==BOARD_OK);
    for(i=0U;i<6000U&&!SampleClock_IsQualified();++i) { Mock_DriverStep(5U); (void)SampleClock_ProbePoll(); }
    assert(SampleClock_IsQualified()&&s_clock.consecutive==2U&&!SampleClock_IsRunning());
}
static void StartStream(void)
{
    Probe();
    assert(AdcStream_Start()==BOARD_OK);
    Mock_DriverFor(100U);
    assert(AdcStream_IsRunning());
}
static adc_diagnostic_t Diagnose(uint32_t mask)
{
    adc_diagnostic_t result={0}; uint32_t i;
    assert(AdcStream_DiagnosticRequest(mask)==BOARD_OK);
    for (i=0U;i<20000U;++i) {
        Mock_DriverStep(5U);
        if (AdcStream_State()==ADC_STREAM_MAINTENANCE) { }
        if (AdcStream_DiagnosticPoll(&result)==BOARD_OK) return result;
    }
    assert(false); return result;
}
static void Produce(uint16_t value)
{
    uint32_t offset;
    mock.buffer[mock.written%BOARD_ADC_RING_SIZE]=value; ++mock.written;
    offset=mock.written%BOARD_ADC_RING_SIZE;
    mock_tim1.CNT=mock.written&65535U; mock_tim15.CNT=mock.written>>16;
    mock_dma.CNDTR=offset==0U?BOARD_ADC_RING_SIZE:BOARD_ADC_RING_SIZE-offset;
    Mock_SetTime(mock.microseconds+10U); AdcStream_Service();
}
static void TestMeanVoltage(void)
{
    /* 已完成一整窗，此时累计器为空；用真实驱动验证一LSB/256的正负变化。 */
    static const struct {
        uint16_t low, high;
        uint32_t high_count, mean_q16;
        int32_t microvolts;
    } cases[]={
        {2047U,2048U,255U,134217472U,-6},
        {2048U,2049U,1U,134217984U,6},
        {2047U,2048U,128U,134184960U,-805},
        {2048U,2049U,128U,134250496U,805},
        {2047U,2049U,128U,134217728U,0},
        {1920U,1920U,0U,125829120U,-206188},
        {2176U,2176U,0U,142606336U,206188},
        {0U,0U,0U,0U,-3299000},
        {4095U,4095U,0U,268369920U,3297389},
    };
    assert(s_power.vdda_mv==3299U);
    uint32_t segment=s_adc.segment, calibrations=s_adc.calibrations;
    for(uint32_t c=0U;c<sizeof(cases)/sizeof(cases[0]);++c) {
        uint64_t before=observed_sum;
        for(uint32_t i=0U;i<256U;++i)
            Produce(i<cases[c].high_count?cases[c].high:cases[c].low);
        assert(s_adc.last_count==256U&&s_adc.last_mean_q16==cases[c].mean_q16);
        assert(s_adc.last_diff_uv==cases[c].microvolts);
        assert(observed_sum-before==(uint64_t)cases[c].high_count*cases[c].high+
                                     (256U-cases[c].high_count)*cases[c].low);
    }
    /* 最后一份64点摘要使窗长从255跨到319，不能硬编码按256点换算。 */
    for(uint32_t i=0U;i<255U;++i)Produce(2048U);
    for(uint32_t i=0U;i<64U;++i) {
        mock.buffer[mock.written%BOARD_ADC_RING_SIZE]=i==0U?2047U:2048U;
        ++mock.written;
    }
    mock_tim1.CNT=mock.written&65535U;mock_tim15.CNT=mock.written>>16;
    mock_dma.CNDTR=BOARD_ADC_RING_SIZE-(mock.written%BOARD_ADC_RING_SIZE);
    Mock_SetTime(mock.microseconds+640U);AdcStream_Service();
    assert(s_adc.last_count==319U&&s_adc.last_mean_q16==134217523U&&s_adc.last_diff_uv==-5);
    assert(s_adc.segment==segment&&s_adc.calibrations==calibrations&&AdcStream_IsRunning());
    assert(s_adc.overruns==0U&&s_adc.dma_errors==0U&&s_adc.clock_errors==0U&&s_adc.read_dropped==0U);
    puts("PASS: real ADC sub-code mean voltage, symmetric rounding, full scale, 319-point window and unchanged raw statistics");
}
static void TestStream(void)
{
    uint32_t i;
    adc_stream_snapshot_t snapshot;
    adc_stream_view_t view;
    /* 预置低电源时不可初始化；监测器不应把默认清零旗标立即视为有效。 */
    PowerMonitor_Init();
    assert(AdcStream_Init()==BOARD_NOT_READY);
    Mock_DriverFor(2995U); assert(!PowerMonitor_CanUseAdc());
    Mock_DriverFor(10U); assert(PowerMonitor_CanUseAdc());
    mock.clock_present=false;
    assert(AdcStream_Init()==BOARD_OK);
    Mock_DriverFor(310U);
    assert(mock.opamp_starts==0U&&mock.dac_starts==0U&&mock.dma_starts==0U);
    CoreReady();
    assert(s_adc.calibrations==2U&&s_adc.calibrations_single==1U&&s_adc.calibrations_differential==1U);
    assert(s_adc.calibration_factor_single==17U&&s_adc.calibration_factor_differential==29U);
    assert(!SampleClock_IsRunning()&&mock.opamp_starts==0U);
    {
        adc_diagnostic_t d=Diagnose(ADC_DIAGNOSTIC_VREFINT);
        assert(d.result==BOARD_OK&&d.sample[3]==1364U&&d.vdda_mv==3299U);
        assert(s_adc.calibrations==2U&&s_adc.diagnostic_discarded>=1U);
        assert(mock.dma_starts==0U);
    }
    PowerMonitor_SetVoltage(3299U,true); PowerMonitor_Booster(false);
    assert(AdcStream_RequestCalibration()==BOARD_OK); CoreReady();
    assert(s_adc.calibrations==4U&&mock.dma_starts==0U);
    EmitterPwm_Init();
    assert(mock.emitter_pin_low);
    assert(AnalogOut_Init()==BOARD_OK&&mock.dac_starts==1U);
    assert(AdcStream_Prepare()==BOARD_OK); Mock_DriverFor(110U);
    assert(AdcStream_FrontendReady());
    Mock_DriverFor(1000U);
    mock.clock_present=true;
    Probe();
    assert(AdcStream_Start()==BOARD_OK);
    for(i=0U;i<12U&&!AdcStream_IsRunning();++i) Mock_DriverStep(5U);
    assert(AdcStream_IsRunning()&&mock.written==0U);
    AdcStream_SetStatsObserver(Observer,NULL);
    Produce(4095U); /* 启动首组不得被统计 */
    for (i = 1U; i <= 512U; ++i) Produce((i & 1U) ? 2000U : 2100U);
    assert(s_adc.samples == 512U);
    assert(s_adc.last_count == 256U && s_adc.last_min == 2000U && s_adc.last_max == 2100U);
    assert(s_adc.last_mean == 2050U && s_adc.last_rms == 50U);
    TestMeanVoltage();
    for (i = 0U; i < 128U; ++i) {
        uint32_t consumed = s_adc.samples;
        uint32_t dropped = s_adc.read_dropped;
        uint32_t retried = s_adc.read_retries;
        uint32_t busy = s_adc.snapshot_busy;
        mock.timer_access_count = 0U;
        /* 轮流击中前快照、视图获取、读取后快照和最终校验的普通采样边沿。 */
        mock.timer_access_target = ((i % 4U) + 1U) * 2U;
        mock.timer_edge_injected = false;
        Produce(2048U);
        assert(mock.timer_edge_injected);
        assert(AdcStream_IsRunning());
        assert(s_adc.overruns == 0U && s_adc.dma_errors == 0U && s_adc.clock_errors == 0U);
        assert(s_adc.read_dropped == dropped); /* 忙状态不得消费或丢弃待提交切片。 */
        assert(s_adc.samples == consumed);
        assert(s_adc.read_retries == retried + 1U && s_adc.snapshot_busy == busy + 1U);
        AdcStream_Service();
        assert(s_adc.samples == consumed + 1U);
        assert(s_adc.read_dropped == dropped);
    }
    assert(AdcStream_GetSnapshot(&snapshot) == BOARD_OK);
    assert(AdcStream_GetView(&snapshot, 1U, 16U, &view) == BOARD_OK);
    assert(view.trigger_tick == snapshot.run_start_ticks + 2U);
    for (i = 0U; i < 8192U; ++i) Produce(2048U);
    assert(AdcStream_IsRunning());
    assert(AdcStream_GetSnapshot(&snapshot) == BOARD_OK);
    assert(AdcStream_ValidateView(&view, &snapshot) == BOARD_EXPIRED);
    assert(!AdcStream_ViewStillValid(&view, &snapshot));
    assert(AdcStream_GetView(&snapshot, 8190U, 16U, &view) == BOARD_OK);
    assert(view.length[0] == 2U && view.length[1] == 14U);
    /* 真正制造消费者长期落后：每圈生产128点、消费上限64点，覆盖仍应报丢弃。 */
    for (i = 0U; i < 140U; ++i) {
        uint32_t j;
        for (j = 0U; j < 128U; ++j) {
            mock.buffer[mock.written % BOARD_ADC_RING_SIZE] = 2048U;
            ++mock.written;
        }
        mock_tim1.CNT = mock.written & 65535U;
        mock_tim15.CNT = mock.written >> 16;
        mock_dma.CNDTR = BOARD_ADC_RING_SIZE - (mock.written % BOARD_ADC_RING_SIZE);
        Mock_SetTime(mock.microseconds+1280U);
        AdcStream_Service();
    }
    assert(AdcStream_IsRunning());
    assert(s_adc.read_overwritten != 0U && s_adc.read_dropped == s_adc.read_overwritten);
    assert(s_adc.backlog_max > (BOARD_ADC_RING_SIZE - BOARD_ADC_READ_GUARD));
    /* 整圈丢失，即使 CNDTR 相同也必须由硬件节拍识别。 */
    TIM1->CNT += 8192U;
    AdcStream_Service();
    assert(AdcStream_State() == ADC_STREAM_FAULT);
    assert(s_adc.fault_reason==ADC_FAULT_PROGRESS_MISMATCH);
    assert((mock_dma.CCR&DMA_CCR_EN)==0U);
    {
        uint32_t fault_ms=s_adc.fault_ms;
        extern void HAL_ADC_ErrorCallback(ADC_HandleTypeDef *adc);
        hadc1.ErrorCode=HAL_ADC_ERROR_OVR;
        HAL_ADC_ErrorCallback(&hadc1);
        AdcStream_Service();
        assert(s_adc.overruns==1U&&s_adc.fault_reason==ADC_FAULT_PROGRESS_MISMATCH&&s_adc.fault_ms==fault_ms);
    }
    assert(PulseOut_IsIdle() && (TIM2->CR1 & TIM_CR1_CEN) == 0U);
    assert((DAC1->CR & DAC_CR_EN1) != 0U && mock.dac_starts == 1U);
}


static void TestRecoveryMaintenance(void)
{
    uint32_t before=s_adc.calibrations;
    assert(AdcStream_Recover()==BOARD_OK); CoreReady();
    assert(mock.reset_count==1U&&s_adc.calibrations==before+2U);
    StartStream();
    {
        uint32_t segment=s_adc.segment;
        adc_diagnostic_t d=Diagnose(ADC_DIAGNOSTIC_ALL);
        assert(d.result==BOARD_OK&&d.sample[0]==2048U&&d.sample[1]==2048U&&d.sample[2]==2048U&&
            d.sample[3]==1364U&&d.sample[4]==2048U);
        assert(d.completed_mask==ADC_DIAGNOSTIC_ALL&&d.pending_mask==0U);
        assert(s_adc.segment==segment+1U&&AdcStream_IsRunning());
        assert(s_adc.calibrations==before+2U); /* 普通通道诊断不能重复ADC校准。 */
        assert(mock.channel==ADC_CHANNEL_5&&mock.single_diff==ADC_DIFFERENTIAL_ENDED);
        mock.tia_code=2052U;
        d=Diagnose(ADC_DIAGNOSTIC_DIFF5);
        assert(d.result==BOARD_OK&&d.sample[4]==2046U&&d.completed_mask==ADC_DIAGNOSTIC_DIFF5);
        mock.tia_code=2044U;
        d=Diagnose(ADC_DIAGNOSTIC_DIFF5);
        assert(d.result==BOARD_OK&&d.sample[4]==2050U);
        mock.tia_code=2052U;
        d=Diagnose(ADC_DIAGNOSTIC_CH6); /* CH6单独请求也必须先解除CH5的差分占用。 */
        assert(d.result==BOARD_OK&&d.sample[1]==2052U);
        assert(mock.single_diff==ADC_DIFFERENTIAL_ENDED&&(ADC1->DIFSEL&(1UL<<5))!=0U);
        mock.tia_code=2048U;
        assert(mock.dac_starts==1U&&mock.opamp_starts==1U);
    }
    assert(AnalogOut_SetThreshold(1234U)==BOARD_OK);
    assert(!AnalogOut_ThresholdSettled()); Mock_DriverFor(2000U); assert(AnalogOut_ThresholdSettled());
    assert(AnalogOut_EnableComparator(true)==BOARD_OK);
    { bool high; assert(AnalogOut_ReadComparator(&high)==BOARD_BUSY); Mock_DriverFor(2000U);
      assert(AnalogOut_EnableComparator(true)==BOARD_OK&&AnalogOut_ReadComparator(&high)==BOARD_OK); }
    assert(AnalogOut_EnableComparator(false)==BOARD_OK);
    assert(EmitterPwm_Configure(1000U,200U)==BOARD_OK&&EmitterPwm_Enable()==BOARD_OK);
    assert(!mock.emitter_pin_low);
    TIM16->CNT=123U;
    assert(EmitterPwm_Configure(800U,100U)==BOARD_OK&&TIM16->CNT==123U);
    EmitterPwm_Disable(); assert(mock.emitter_pin_low);
    /* 运行中诊断超时须回到CH8新段，保留失败结果和DAC。 */
    assert(AdcStream_DiagnosticRequest(ADC_DIAGNOSTIC_CH5)==BOARD_OK);
    mock.software_conversions=false;
    Mock_DriverFor(15000U);
    mock.software_conversions=true;
    Mock_DriverFor(30000U);
    { adc_diagnostic_t d; assert(AdcStream_DiagnosticPoll(&d)==BOARD_OK&&d.result==BOARD_ERROR&&AdcStream_IsRunning());
      assert(d.completed_mask==0U&&d.pending_mask==ADC_DIAGNOSTIC_CH5); }
    /* 停钟边界与硬件32位回绕。 */
    {
        uint64_t a,b; TIM1->CNT=65534U; TIM15->CNT=65535U;
        assert(SampleClock_Capture(&a,NULL,NULL)==BOARD_OK);
        TIM1->CNT=1U; TIM15->CNT=0U;
        assert(SampleClock_Capture(&b,NULL,NULL)==BOARD_OK&&b-a==3U);
    }
    mock.clock_present=false; TIM1->CNT=0U;
    Mock_DriverFor(3000U); assert(AdcStream_State()==ADC_STREAM_FAULT);
    assert((DAC1->CR&DAC_CR_EN1)!=0U);
    assert(AdcStream_Recover()==BOARD_OK); CoreReady();
    assert(!SampleClock_IsRunning()); /* 外部时钟缺失仍可完成ADC内核恢复。 */
    assert(AdcStream_Start()==BOARD_NOT_READY);
}
static void TestTimeout(const char *scenario)
{
    bool cal=strcmp(scenario,"cal_timeout")==0;
    bool diffcal=strcmp(scenario,"diff_cal_timeout")==0;
    bool ready=strcmp(scenario,"ready_timeout")==0;
    bool stopping=strcmp(scenario,"stop_timeout")==0;
    bool disabling=strcmp(scenario,"disable_timeout")==0;
    Mock_Init();PowerMonitor_Init();Mock_DriverFor(3010U);
    mock.calibration_completes=!cal;mock.ready_completes=!ready;
    mock.differential_calibration_completes=!diffcal;
    assert(AdcStream_Init()==BOARD_OK);
    if(cal||diffcal||ready) {
        Mock_DriverFor(20000U);
        assert(AdcStream_State()==ADC_STREAM_FAULT);
        assert(mock.opamp_starts==0U&&mock.dac_starts==0U&&!SampleClock_IsRunning());
        assert(s_adc.failure_stage==((cal||diffcal)?ADC_START_CALIBRATION:ADC_START_ENABLE));
        if(diffcal) assert(s_adc.calibrations_single==1U&&s_adc.calibrations_differential==0U&&!AdcStream_IsCoreReady());
        mock.calibration_completes=mock.ready_completes=true;
        mock.differential_calibration_completes=true;
        assert(AdcStream_Recover()==BOARD_OK);CoreReady();
        assert(mock.reset_count==1U);
    } else {
        CoreReady();PowerMonitor_SetVoltage(3299U,true);
        assert(AdcStream_Prepare()==BOARD_OK);Mock_DriverFor(110U);
        if(strcmp(scenario,"dma_arm_failure")==0) {
            mock.dma_arming_fails=true;Probe();assert(AdcStream_Start()==BOARD_OK);Mock_DriverFor(100U);
            assert(AdcStream_State()==ADC_STREAM_FAULT&&s_adc.fault_reason==ADC_FAULT_DRIVER);
            assert(!SampleClock_IsRunning()&&(mock_dma.CCR&DMA_CCR_EN)==0U);
        } else if(strcmp(scenario,"bad_clock")==0) {
            uint32_t i;mock.clock_hz=50000U;
            assert(SampleClock_ProbeRequest()==BOARD_OK);
            for(i=0U;i<210000U;++i) { Mock_DriverStep(5U);(void)SampleClock_ProbePoll(); }
            assert(!SampleClock_IsQualified()&&s_clock.timeouts==1U&&mock.dma_starts==0U);
            mock.clock_hz=100000U;
            for(i=0U;i<8000U&&!SampleClock_IsQualified();++i) { Mock_DriverStep(5U);(void)SampleClock_ProbePoll(); }
            assert(SampleClock_IsQualified());
        } else if(stopping||disabling) {
            StartStream();mock.stop_completes=!stopping;mock.disable_completes=!disabling;
            assert(AdcStream_Stop()==BOARD_OK);Mock_DriverFor(20000U);
            assert(AdcStream_State()==ADC_STREAM_FAULT);
            mock.stop_completes=mock.disable_completes=true;
            assert(AdcStream_Recover()==BOARD_OK);CoreReady();
        } else {
            uint32_t i, discarded=s_adc.diagnostic_discarded;
            adc_diagnostic_t d;
            assert(AdcStream_DiagnosticRequest(ADC_DIAGNOSTIC_VREFINT)==BOARD_OK);
            for(i=0U;i<1000U&&s_adc.diagnostic_groups<8U;++i) Mock_DriverStep(5U);
            Mock_DriverStep(2000U);
            Mock_DriverFor(4000U);
            assert(AdcStream_DiagnosticPoll(&d)==BOARD_OK&&d.result==BOARD_OK);
            assert(s_adc.diagnostic_discarded>=discarded+2U&&d.sample[3]==1364U);
        }
    }
    printf("PASS: real hardware state-machine %s and recovery\n",scenario);
}

int main(int argc,char **argv)
{
    if(argc>1) { TestTimeout(argv[1]);return 0; }
    Mock_Init();
    TestStream(); TestRecoveryMaintenance();
    assert(observed>1000U);
    puts("PASS: real ADC independent calibration, VREFINT, 32-point diagnostics, validated statistics, BUSY/overwrite regression, recovery, DAC/GPIO/PWM");
    return 0;
}
