#ifndef APP_MAIN_APP_H
#define APP_MAIN_APP_H

#include <stdint.h>

void App_Init(void);
void App_Loop(void);
void App_OnTick1ms(void);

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
} main_app_metrics_t;

extern volatile main_app_metrics_t s_app;

#endif
