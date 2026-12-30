#include "mock_runtime.h"
#include "main_app.h"
#include "adc_stream.h"
#include "analog_out.h"
#include "power_monitor.h"
#include "startup_cal.h"
#include "startup_config.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

void HAL_ADC_ErrorCallback(ADC_HandleTypeDef *adc);

_Static_assert(APP_ANALOG_CHECK_BYPASS == 1, "This integration test requires the bypass variant");

static void WaitStage(app_startup_stage_t stage, uint32_t milliseconds)
{
    uint32_t i;
    for (i = 0U; i < milliseconds * 200U; ++i) {
        Mock_AppStep(5U);
        if (s_app.startup_stage == (uint32_t)stage)
            return;
    }
    fprintf(stderr, "wanted stage %u got %u faults=%x bypass=%u checks=%x\n", (unsigned)stage,
            (unsigned)s_app.startup_stage, (unsigned)s_app.faults,
            (unsigned)s_app.analog_bypass_active, (unsigned)s_app.analog_check_faults);
    assert(false);
}

static void Command(uint32_t command, uint32_t arg0)
{
    s_app.arg0 = arg0;
    s_app.arg1 = 0U;
    s_app.command = command;
    Mock_AppStep(5U);
    assert(s_app.command_result == BOARD_OK);
}

int main(int argc, char **argv)
{
    const char *scenario = argc > 1 ? argv[1] : "normal";
    uint32_t expected = APP_ANALOG_REFERENCE_UNSTABLE;
    Mock_Init();
    if (strcmp(scenario, "csv_common") == 0) {
        mock.reference_code = 2039U;
        mock.tia_code = 138U;
        expected |= APP_ANALOG_COMMON_MODE;
    } else if (strcmp(scenario, "reference") == 0) {
        mock.reference_code = 1500U;
        expected |= APP_ANALOG_REFERENCE_RANGE | APP_ANALOG_COMMON_MODE;
    } else if (strcmp(scenario, "input_clip") == 0) {
        mock.tia_code = 0U;
        expected |= APP_ANALOG_INPUT_RANGE | APP_ANALOG_COMMON_MODE;
    } else if (strcmp(scenario, "diff_clip") == 0) {
        mock.reference_code = 4095U;
        mock.tia_code = 0U;
        expected |= APP_ANALOG_REFERENCE_RANGE | APP_ANALOG_INPUT_RANGE | APP_ANALOG_DIFF_RANGE;
    } else if (strcmp(scenario, "config_invalid") == 0)
        mock.config_faults = BOARD_CONFIG_ADC;
    else if (strcmp(scenario, "power_wait") == 0)
        PWR->SR2 = PWR_SR2_PVDO;
    else if (strcmp(scenario, "vdda_invalid") == 0)
        mock.vref_code = 1875U;
    else if (strcmp(scenario, "clock_missing") == 0)
        mock.clock_present = false;
    App_Init();
    assert(s_app.analog_bypass_enabled == 1U);
    if (strcmp(scenario, "config_invalid") == 0) {
        Mock_AppFor(100000U);
        assert(s_app.startup_stage == APP_START_FAULT && mock.dma_starts == 0U);
        assert(s_app.analog_bypass_active == 0U && (s_app.local_faults & BOARD_CONFIG_ADC) != 0U);
        goto passed;
    }
    if (strcmp(scenario, "power_wait") == 0) {
        Mock_AppFor(2100000U);
        assert(mock.adc_inits == 0U && mock.dma_starts == 0U && s_app.analog_bypass_active == 0U);
        assert((s_app.local_faults & (1UL << 21)) != 0U);
        PWR->SR2 = 0U;
    }
    if (strcmp(scenario, "vdda_invalid") == 0) {
        Mock_AppFor(2100000U);
        assert(s_app.startup_stage == APP_START_SUPPLY && mock.dma_starts == 0U);
        assert(s_app.analog_bypass_active == 0U && !PowerMonitor_IsQualified());
        mock.vref_code = 1364U;
    }
    if (strcmp(scenario, "diagnostic_failure") == 0) {
        WaitStage(APP_START_ANALOG, 1000U);
        mock.software_conversions = false;
        Mock_AppFor(100000U);
        assert(mock.dma_starts == 0U && s_app.analog_bypass_active == 0U && s_cal.valid == 0U);
        goto passed;
    }
    if (strcmp(scenario, "clock_missing") == 0) {
        WaitStage(APP_START_CLOCK, 1000U);
        Mock_AppFor(1100000U);
        assert(s_app.analog_bypass_active == 1U && mock.dma_starts == 0U);
        assert((s_app.local_faults & (1UL << 23)) != 0U);
        mock.clock_present = true;
    }
    if (strcmp(scenario, "boot_drop") == 0) {
        WaitStage(APP_START_SELFTEST, 1000U);
        Mock_AppStep(5U);
        ++s_adc.read_dropped;
        WaitStage(APP_START_FAULT, 100U);
        assert(s_app.boot_status == 2U && (s_app.local_faults & (1UL << 20)) != 0U);
        assert(s_app.analog_bypass_active == 1U && s_cal.valid == 0U);
        goto passed;
    }
    WaitStage(APP_START_RAW, 1500U);
    assert(s_app.analog_bypass_active == 1U && s_app.analog_check_faults == expected);
    assert(s_app.analog_bypassed_faults == expected && s_app.analog_ready == 0U);
    assert(s_app.hardware_ready == 1U && s_app.boot_status == 1U && s_app.dark_cal_valid == 0U);
    assert(s_app.measurement_ready == 0U && s_cal.valid == 0U && s_cal.accepted_points == 0U);
    assert((s_app.local_faults & (1UL << 22)) == 0U && s_adc.calibrations == 4U);
    assert(mock.dma_starts == 1U && mock.single_diff == ADC_DIFFERENTIAL_ENDED);
    assert(mock.dac_starts == 1U && mock.emitter_pin_low);
    if (strcmp(scenario, "csv_common") == 0) {
        Mock_AppFor(31000000U);
        assert(s_app.startup_stage == APP_START_RAW && s_app.analog_ready == 0U && s_cal.valid == 0U);
        assert((s_app.local_faults & (1UL << 22)) == 0U && mock.dma_starts == 1U);
    }
    if (strcmp(scenario, "adc_error") == 0) {
        hadc1.ErrorCode = HAL_ADC_ERROR_DMA;
        HAL_ADC_ErrorCallback(&hadc1);
        Mock_AppStep(5U);
        assert(AdcStream_State() == ADC_STREAM_FAULT && s_app.hardware_ready == 0U);
        assert(s_adc.dma_errors == 1U && (s_app.local_faults & (1UL << 19)) != 0U);
        goto passed;
    }
    if (strcmp(scenario, "maintenance") == 0) {
        uint32_t segment = s_adc.segment;
        Command(2U, ADC_DIAGNOSTIC_FRONTEND);
        Mock_AppFor(100000U);
        assert(s_adc.segment == segment + 1U && s_app.boot_status == 1U && s_cal.valid == 0U);
        Command(13U, 1U);
        WaitStage(APP_START_RAW, 1500U);
        assert(s_app.analog_bypass_active == 1U && s_app.analog_ready == 0U && s_cal.valid == 0U);
        Command(3U, 3072U);
        Mock_AppFor(10000U);
        Command(8U, 1U);
        assert(s_analog.comparator_enabled == 1U && mock.dac_code == 3072U);
        Command(8U, 0U);
        Command(9U, 0U);
        WaitStage(APP_START_STOPPED, 100U);
        Command(10U, 0U);
        WaitStage(APP_START_RAW, 1000U);
        assert(s_app.analog_ready == 0U && s_app.dark_cal_valid == 0U && s_app.boot_status == 1U);
        assert((DAC1->CR & DAC_CR_EN1) != 0U);
    }
passed:
    printf("PASS: analog bypass %s, measured evidence preserved and hardware gates retained\n", scenario);
    return 0;
}
