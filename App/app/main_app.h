#ifndef APP_MAIN_APP_H
#define APP_MAIN_APP_H

#include <stdint.h>

void App_Init(void);
void App_Loop(void);
void App_OnTick1ms(void);

/* 调试邮箱：主机协议尚未定义；在调试器写参后最后写 command。 */
extern volatile uint32_t s_app_command;
extern volatile uint32_t s_app_arg0;
extern volatile uint32_t s_app_arg1;
extern volatile uint32_t s_app_command_result;
extern volatile uint32_t s_app_state;
extern volatile uint32_t s_app_faults;
extern volatile uint32_t s_app_fault_history;
extern volatile uint32_t s_app_loop_max_us;
extern volatile uint32_t s_app_diag_ch5;
extern volatile uint32_t s_app_diag_ch6;
extern volatile uint32_t s_app_diag_ch8;
extern volatile uint32_t s_app_diag_result;
extern volatile uint32_t s_app_boot_samples;
extern volatile uint32_t s_app_boot_status;
extern volatile uint32_t s_app_last_rx_id;

#endif
