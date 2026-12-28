#include "main_app.h"
#include "board.h"
#include "adc_stream.h"
#include "analog_out.h"
#include "board_led.h"
#include "can_raw.h"
#include "emitter_pwm.h"
#include "pulse_out.h"
#include "sample_clock.h"

static bool s_initialized;
static volatile uint32_t s_tick_pending;
static uint32_t s_last_loop_cycles;
static uint32_t s_boot_start_ms;
static uint32_t s_boot_start_samples;
static uint32_t s_initialization_faults;
static bool s_boot_started;
static bool s_boot_complete;
volatile uint32_t s_app_command;
volatile uint32_t s_app_arg0;
volatile uint32_t s_app_arg1;
volatile uint32_t s_app_command_result;
volatile uint32_t s_app_state;
volatile uint32_t s_app_faults;
volatile uint32_t s_app_fault_history;
volatile uint32_t s_app_loop_max_us;
volatile uint32_t s_app_diag_ch5;
volatile uint32_t s_app_diag_ch6;
volatile uint32_t s_app_diag_ch8;
volatile uint32_t s_app_diag_result;
volatile uint32_t s_app_boot_samples;
volatile uint32_t s_app_boot_status;
volatile uint32_t s_app_last_rx_id;

const char g_firmware_version[] __attribute__((section(".firmware_info"), used)) = "0.1.1-adc-read-retry";
const char g_firmware_build[] __attribute__((section(".firmware_info"), used)) = __DATE__ " " __TIME__;

static void App_DebugCommand(void)
{
    uint32_t command = s_app_command;
    uint32_t arg0 = s_app_arg0;
    uint32_t arg1 = s_app_arg1;
    board_result_t result = BOARD_INVALID;
    uint64_t now;
    if (command == 0U) return;
    s_app_command = 0U;
    switch (command) {
    case 1U:
        result = AdcStream_Recover();
        if (result == BOARD_OK) { s_boot_complete = false; s_boot_started = false; }
        break;
    case 2U:
        result = AdcStream_DiagnosticRequest(arg0);
        break;
    case 3U:
        result = (arg0 <= 4095U) ? AnalogOut_SetThreshold((uint16_t)arg0) : BOARD_INVALID;
        break;
    case 4U:
        result = EmitterPwm_Configure(arg0, arg1);
        break;
    case 5U:
        result = (AdcStream_IsRunning() && (s_app_boot_status == 1U)) ?
                  EmitterPwm_Enable() : BOARD_NOT_READY;
        break;
    case 6U:
        EmitterPwm_Disable();
        result = BOARD_OK;
        break;
    case 7U:
        if (AdcStream_IsRunning() && (s_app_boot_status == 1U) && (arg0 < 2U) &&
            (SampleClock_Capture(&now, NULL, NULL) == BOARD_OK))
            result = PulseOut_Schedule((pulse_channel_t)arg0, now + arg1);
        else result = BOARD_BUSY;
        break;
    case 8U:
        result = AnalogOut_EnableComparator(arg0 != 0U);
        break;
    case 9U:
        result = AdcStream_Stop();
        break;
    case 10U:
        result = AdcStream_Start();
        if (result == BOARD_OK) { s_boot_complete = false; s_boot_started = false; }
        break;
    case 11U:
        BoardLed_ConfirmEvent();
        result = BOARD_OK;
        break;
    case 12U:
        if (arg0 <= 0x7FFU) {
            can_raw_frame_t frame = {.id = (uint16_t)arg0, .dlc = 4U};
            uint32_t i;
            for (i = 0U; i < 4U; ++i) frame.data[i] = (uint8_t)(arg1 >> (i * 8U));
            result = CanRaw_Send(&frame);
        }
        break;
    default:
        break;
    }
    s_app_command_result = (uint32_t)result;
}

void App_Init(void)
{
    Board_InitRuntime();
    BoardLed_Init();
    EmitterPwm_Init();
    PulseOut_Init();
    s_app_faults = Board_CheckConfiguration();
    if (AnalogOut_Init() != BOARD_OK) s_app_faults |= 1UL << 16;
    if (s_app_faults == 0U) {
        if (CanRaw_Init() != BOARD_OK) s_app_faults |= 1UL << 17;
        if (AdcStream_Start() != BOARD_OK) s_app_faults |= 1UL << 18;
    }
    s_boot_start_ms = HAL_GetTick();
    s_initialization_faults = s_app_faults;
    s_app_fault_history = s_app_faults;
    s_last_loop_cycles = DWT->CYCCNT;
    s_initialized = true;
}

void App_Loop(void)
{
    adc_diagnostic_t diagnostic;
    can_raw_frame_t frame;
    uint32_t now = HAL_GetTick();
    uint32_t elapsed = (DWT->CYCCNT - s_last_loop_cycles) / (BOARD_CORE_HZ / 1000000UL);
    s_last_loop_cycles = DWT->CYCCNT;
    if (elapsed > s_app_loop_max_us) s_app_loop_max_us = elapsed;
    AdcStream_Service();
    PulseOut_Service();
    if (AdcStream_DiagnosticPoll(&diagnostic) == BOARD_OK) {
        s_app_diag_ch5 = diagnostic.sample[0];
        s_app_diag_ch6 = diagnostic.sample[1];
        s_app_diag_ch8 = diagnostic.sample[2];
        s_app_diag_result = diagnostic.result;
    }
    App_DebugCommand();
    /* BSP 阶段只排空原始帧，无命令解释、回显或主动业务帧。 */
    if (CanRaw_Receive(&frame) == BOARD_OK) s_app_last_rx_id = frame.id;
    CanRaw_Service();
    if (!s_boot_complete && AdcStream_IsRunning()) {
        if (!s_boot_started) {
            s_boot_started = true;
            s_boot_start_ms = now;
            s_boot_start_samples = s_adc_samples;
            s_app_boot_status = 0U;
        } else if ((now - s_boot_start_ms) >= 20U) {
            uint32_t duration = now - s_boot_start_ms;
            uint32_t expected = duration * (BOARD_SAMPLE_HZ / 1000UL);
            s_app_boot_samples = s_adc_samples - s_boot_start_samples;
            s_app_boot_status = ((s_app_boot_samples >= expected * 9U / 10U) &&
                                (s_app_boot_samples <= expected * 11U / 10U)) ? 1U : 2U;
            s_boot_complete = true;
            if (s_app_boot_status == 2U) (void)AdcStream_Stop();
        }
    }
    s_app_state = (uint32_t)AdcStream_State();
    s_app_faults = s_initialization_faults;
    if (s_app_state == ADC_STREAM_FAULT) s_app_faults |= 1UL << 19;
    if (s_app_boot_status == 2U) s_app_faults |= 1UL << 20;
    s_app_fault_history |= s_app_faults;
    if (s_tick_pending != 0U) {
        uint32_t saved = Board_IrqSave();
        s_tick_pending = 0U;
        Board_IrqRestore(saved);
        BoardLed_Service();
        if ((s_app_faults != 0U) || (s_can_bus_off != 0U))
            BoardLed_SetStatus(((now / 100U) & 1U) != 0U);
        else if (AdcStream_IsRunning()) BoardLed_SetStatus(true);
        else BoardLed_SetStatus(((now / 500U) & 1U) != 0U);
    }
}

void App_OnTick1ms(void)
{
    if (s_initialized) s_tick_pending = 1U;
}
