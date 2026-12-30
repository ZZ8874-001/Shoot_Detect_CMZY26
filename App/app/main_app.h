#ifndef APP_MAIN_APP_H
#define APP_MAIN_APP_H

#include <stdint.h>

void App_Init(void);
void App_Loop(void);
void App_OnTick1ms(void);

typedef enum {
    APP_START_POWER_WAIT = 0,
    APP_START_ADC,
    APP_START_SUPPLY,
    APP_START_FORMAL_CAL,
    APP_START_SUPPLY_VERIFY,
    APP_START_FRONTEND,
    APP_START_ANALOG,
    APP_START_CLOCK,
    APP_START_STREAM,
    APP_START_SELFTEST,
    APP_START_DARK_CAL,
    APP_START_DARK_READY,
    APP_START_RAW,
    APP_START_STOPPED,
    APP_START_FAULT
} app_startup_stage_t;

enum {
    APP_READY_POWER = 1UL << 0,
    APP_READY_ADC = 1UL << 1,
    APP_READY_FRONTEND = 1UL << 2,
    APP_READY_CLOCK = 1UL << 3,
    APP_READY_STREAM = 1UL << 4,
    APP_READY_ANALOG = 1UL << 5,
    APP_READY_DARK = 1UL << 6,
    APP_READY_DAC = 1UL << 7,
    APP_READY_ALL = (1UL << 8) - 1UL
};

enum {
    APP_ANALOG_REFERENCE_RANGE = 1UL << 0,
    APP_ANALOG_INPUT_RANGE = 1UL << 1,
    APP_ANALOG_DIFF_RANGE = 1UL << 2,
    APP_ANALOG_COMMON_MODE = 1UL << 3,
    APP_ANALOG_REFERENCE_UNSTABLE = 1UL << 4
};

/* 调试邮箱：主机协议尚未定义；在调试器写参后最后写 command。 */
typedef struct {
    uint32_t command;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t command_result;
    uint32_t state;
    uint32_t faults;
    uint32_t fault_history;
    uint32_t loop_max_us;
    uint32_t diag_ch5;
    uint32_t diag_ch6;
    uint32_t diag_ch8;
    uint32_t diag_result;
    uint32_t boot_samples;
    uint32_t boot_status;
    uint32_t last_rx_id;
    uint32_t reset_csr;
    uint32_t startup_stage;
    uint32_t ready_mask;
    uint32_t pending_mask;
    uint32_t startup_elapsed_ms;
    uint32_t stage_elapsed_ms;
    uint32_t startup_timeouts;
    uint32_t timeout_mask;
    uint32_t clock_probe_ticks;
    uint32_t clock_probe_ms;
    uint32_t hardware_ready;
    uint32_t analog_ready;
    uint32_t dark_cal_valid;
    uint32_t measurement_ready;
    uint32_t communication_ready;
    uint32_t config_faults;
    uint32_t local_faults;
    uint32_t communication_faults;
    uint32_t vdda_mv;
    uint32_t reference_mv;
    uint32_t diag_vrefint;
    uint32_t config_generation;
    uint32_t failure_stage;
    uint32_t failure_reason;
    uint32_t calibration_source;
    uint32_t diag_requested_mask, diag_valid_mask, diag_opamp_csr, diag_ms;
    uint32_t diag_ch5_ms, diag_ch6_ms, diag_ch8_ms, diag_vrefint_ms;
    uint32_t diag_diff5, diag_diff5_ms, common_mode_mv, common_mode_ok;
    int32_t diag_diff_uv;
    uint32_t analog_bypass_enabled, analog_bypass_active;
    uint32_t analog_check_faults, analog_bypassed_faults;
} main_app_metrics_t;

extern volatile main_app_metrics_t s_app;

#endif
