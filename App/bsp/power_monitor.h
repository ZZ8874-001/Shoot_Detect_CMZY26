#ifndef APP_POWER_MONITOR_H
#define APP_POWER_MONITOR_H

#include "board.h"

typedef struct {
    uint32_t sr2, minimum_ready, qualified, generation, vdda_mv;
    uint32_t elapsed_ms, timeouts, losses, first_failure_sr2;
    uint32_t cr2, status_gate_mask, blocking_flags, config_valid;
    uint32_t vdda_independent, pvm4_enabled;
    uint32_t first_failure_cr2, first_failure_valid;
} power_monitor_metrics_t;
extern volatile power_monitor_metrics_t s_power;
void PowerMonitor_Init(void);
void PowerMonitor_Service(void);
bool PowerMonitor_CanUseAdc(void);
bool PowerMonitor_IsQualified(void);
void PowerMonitor_SetVoltage(uint32_t millivolts, bool qualified);
void PowerMonitor_Booster(bool enabled);

#endif
