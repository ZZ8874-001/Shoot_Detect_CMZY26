#include "power_monitor.h"

typedef struct {
    uint32_t enabled_ms, good_ms, waiting_ms;
    bool good_started, timed_out, was_ready;
} power_monitor_private_t;
static power_monitor_private_t s_power_private;
volatile power_monitor_metrics_t s_power;

static void PowerMonitor_CaptureFailure(void)
{
    if (s_power.first_failure_valid == 0U) {
        s_power.first_failure_sr2 = s_power.sr2;
        s_power.first_failure_cr2 = s_power.cr2;
        s_power.first_failure_valid = 1U;
    }
}

void PowerMonitor_Init(void)
{
    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_RCC_SYSCFG_CLK_ENABLE();
    /* RM0394 §5.2.3：VDDA与VDD同源时按已供电处理，无需强制PVM门。
     * 本板经L9同源；不以未验证的PVM状态阻止ADC取得真实VREFINT读数。
     * 独立VDDA变体保留严格PVM4门；两种拓扑均必须通过后续电压实测。 */
    MODIFY_REG(PWR->CR2, PWR_CR2_PLS | PWR_CR2_PVDE | PWR_CR2_PVME4,
               PWR_PVDLEVEL_6 | PWR_CR2_PVDE | (BOARD_VDDA_INDEPENDENT ? PWR_CR2_PVME4 : 0U));
    s_power_private = (power_monitor_private_t){.enabled_ms = HAL_GetTick(), .waiting_ms = HAL_GetTick()};
    s_power = (power_monitor_metrics_t){.generation = 1U,
                                        .vdda_independent = BOARD_VDDA_INDEPENDENT,
                                        .status_gate_mask =
                                            PWR_SR2_PVDO | (BOARD_VDDA_INDEPENDENT ? PWR_SR2_PVMO4 : 0U)};
}

void PowerMonitor_Service(void)
{
    uint32_t now = HAL_GetTick();
    bool good;
    uint32_t expected = PWR_PVDLEVEL_6 | PWR_CR2_PVDE;
    uint32_t config_mask = PWR_CR2_PLS | PWR_CR2_PVDE;
    s_power.cr2 = PWR->CR2;
    s_power.sr2 = PWR->SR2;
    s_power.pvm4_enabled = (s_power.cr2 & PWR_CR2_PVME4) != 0U;
    if (BOARD_VDDA_INDEPENDENT) {
        expected |= PWR_CR2_PVME4;
        config_mask |= PWR_CR2_PVME4;
    }
    s_power.config_valid = ((s_power.cr2 & config_mask) == expected) ? 1U : 0U;
    s_power.blocking_flags = s_power.sr2 & s_power.status_gate_mask;
    s_power.elapsed_ms = now - s_power_private.enabled_ms;
    good = (s_power.elapsed_ms >= 1U) && (s_power.config_valid != 0U) && (s_power.blocking_flags == 0U);
    if (good) {
        if (!s_power_private.good_started) {
            s_power_private.good_started = true;
            s_power_private.good_ms = now;
        }
        s_power.minimum_ready = ((now - s_power_private.good_ms) >= 2U) ? 1U : 0U;
    } else {
        s_power_private.good_started = false;
        s_power.minimum_ready = 0U;
    }
    if (s_power.minimum_ready == 0U) {
        if (s_power_private.was_ready) {
            ++s_power.generation;
            ++s_power.losses;
            s_power_private.waiting_ms = now;
            s_power_private.timed_out = false;
            PowerMonitor_CaptureFailure();
        }
        s_power.qualified = 0U;
    }
    /* 板级最低门通过不代表实测VDDA稳定，两个等待阶段共用电源超时。 */
    if ((s_power.qualified == 0U) && !s_power_private.timed_out &&
        ((now - s_power_private.waiting_ms) >= BOARD_POWER_TIMEOUT_MS)) {
        s_power_private.timed_out = true;
        ++s_power.timeouts;
        PowerMonitor_CaptureFailure();
    }
    s_power_private.was_ready = s_power.minimum_ready != 0U;
}

bool PowerMonitor_CanUseAdc(void)
{
    return s_power.minimum_ready != 0U;
}
bool PowerMonitor_IsQualified(void)
{
    return PowerMonitor_CanUseAdc() && (s_power.qualified != 0U);
}
void PowerMonitor_SetVoltage(uint32_t millivolts, bool qualified)
{
    s_power.vdda_mv = millivolts;
    if (!qualified && (s_power.qualified != 0U)) {
        ++s_power.generation;
        ++s_power.losses;
        s_power_private.waiting_ms = HAL_GetTick();
        s_power_private.timed_out = false;
    }
    s_power.qualified = (qualified && PowerMonitor_CanUseAdc()) ? 1U : 0U;
    if (s_power.qualified != 0U)
        s_power_private.timed_out = false;
}

void PowerMonitor_Booster(bool enabled)
{
    if (enabled)
        SET_BIT(SYSCFG->CFGR1, SYSCFG_CFGR1_BOOSTEN);
    else
        CLEAR_BIT(SYSCFG->CFGR1, SYSCFG_CFGR1_BOOSTEN);
}
