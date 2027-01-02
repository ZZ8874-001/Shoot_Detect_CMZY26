#ifndef APP_MAIN_APP_H
#define APP_MAIN_APP_H

#include "board.h"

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
    APP_START_FAULT,
    APP_START_LIGHT_PREPARE,
    APP_START_LIGHT_ANALOG,
    APP_START_LIGHT_CAL,
    APP_START_READY,
    APP_START_HP_OFF,
    APP_START_HP_DARK_SETTLE,
    APP_START_HP_ON,
    APP_START_HP_LIGHT_SETTLE,
    APP_START_RESERVED23,
    APP_START_RESERVED24,
    APP_START_HP_PRECHECK,
    APP_START_STORE_STOP,
    APP_START_STORE_WRITE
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
    APP_READY_LIGHT = 1UL << 8,
    APP_READY_EMITTER = 1UL << 9,
    APP_READY_HIGHPASS = 1UL << 10,
    APP_READY_REQUIRED = (1UL << 10) - 1UL,
    APP_READY_ALL = (1UL << 11) - 1UL
};

enum {
    APP_ANALOG_REFERENCE_RANGE = 1UL << 0,
    APP_ANALOG_INPUT_RANGE = 1UL << 1,
    APP_ANALOG_DIFF_RANGE = 1UL << 2,
    APP_ANALOG_COMMON_MODE = 1UL << 3,
    APP_ANALOG_REFERENCE_UNSTABLE = 1UL << 4
};

/* s_app.local_faults / communication_faults / faults 的应用级故障位；bit0-8 来自 BOARD_CONFIG_*。 */
enum {
    APP_FAULT_ANALOG = 1UL << 16,        /* 模拟输出/DAC 初始化失败 */
    APP_FAULT_COMMUNICATION = 1UL << 17, /* CAN 启动/通信故障，仅计入 communication_faults */
    APP_FAULT_ADC_START = 1UL << 18,     /* ADC 准备/启动失败 */
    APP_FAULT_ADC_STREAM = 1UL << 19,    /* ADC 数据流故障 */
    APP_FAULT_BOOT_RATE = 1UL << 20,     /* 20 ms 采样速率自检失败 */
    APP_FAULT_POWER_TIMEOUT = 1UL << 21, /* 电源确认等待超时 */
    APP_FAULT_TASK_TIMEOUT = 1UL << 22,  /* 前端检查/暗场标定任务超时或无效 */
    APP_FAULT_CLOCK_TIMEOUT = 1UL << 23, /* 外部时钟探测超时 */
    APP_FAULT_EMITTER = 1UL << 24,       /* 发射配置/使能或运行保持失败 */
    APP_FAULT_HIGHPASS = 1UL << 25,      /* 时间常数未取得可信的一阶模型；不停止原始采样 */
    APP_FAULT_STORE = 1UL << 26
};

/* 调试邮箱命令号（Docs/Driver_Bringup.md）；在调试器写 arg0/arg1 后最后写 command。 */
typedef enum {
    APP_CMD_RECOVER = 1U,
    APP_CMD_DIAGNOSTIC,
    APP_CMD_DAC,
    APP_CMD_EMITTER_CONFIG,
    APP_CMD_EMITTER_ENABLE,
    APP_CMD_EMITTER_DISABLE,
    APP_CMD_PULSE,
    APP_CMD_COMPARATOR,
    APP_CMD_STOP,
    APP_CMD_START,
    APP_CMD_LED_TEST,
    APP_CMD_CAN_TEST,
    APP_CMD_APPLY_CONFIG,
    APP_CMD_CANCEL_CAL,
    APP_CMD_HIGHPASS_CAL,
    APP_CMD_SAVE_CAL,
    APP_CMD_GATE_MODE = 17,
    APP_CMD_GATE_APPLY_PROFILE = 18,
    APP_CMD_GATE_SAVE_PROFILE = 19,
    APP_CMD_GATE_EPOCH = 20
} app_command_t;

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
    uint32_t failure_phase;
    uint32_t calibration_source;
    uint32_t diag_requested_mask, diag_valid_mask, diag_ms;
    uint32_t diag_diff5, common_mode_mv, common_mode_ok;
    int32_t diag_diff_uv;
    uint32_t analog_check_faults;
    uint32_t calibration_phase, dark_cal_done, light_cal_valid;
    uint32_t highpass_cal_valid;
    uint32_t calibration_active, calibration_request_source, calibration_job_ms;
    uint32_t stored_record_valid, stored_record_applied;
} main_app_metrics_t;

extern volatile main_app_metrics_t s_app;
/* 主循环入口；source=1调试、2总线，受理与完成分开。 */
board_result_t App_HighpassRequest(bool empty_confirmed, uint32_t source, uint32_t *job_id);
board_result_t App_HighpassCancel(uint32_t job_id);
board_result_t App_CalibrationSave(uint32_t job_id);

#endif
