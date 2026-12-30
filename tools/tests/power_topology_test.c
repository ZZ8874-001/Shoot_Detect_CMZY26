#include "power_monitor.h"
#include <assert.h>
#include <stdio.h>

PWR_TypeDef mock_pwr;
SYSCFG_TypeDef mock_syscfg;
static uint32_t now_ms;
uint32_t HAL_GetTick(void) { return now_ms; }
static void At(uint32_t time)
{
    now_ms = time;
    PowerMonitor_Service();
}

int main(void)
{
    /* 台架CSV原始值：REGLPS=1、PVMO4=1、PVDO=0。 */
    PWR->SR2 = 0x8100U;
    PowerMonitor_Init();
    At(0U);
    assert(!PowerMonitor_CanUseAdc());
    At(1U);
    At(3U);
    assert(s_power.config_valid == 1U);
    assert(s_power.vdda_independent == BOARD_VDDA_INDEPENDENT);
    if (BOARD_VDDA_INDEPENDENT) {
        assert(s_power.status_gate_mask == (PWR_SR2_PVDO | PWR_SR2_PVMO4));
        assert(s_power.pvm4_enabled == 1U && !PowerMonitor_CanUseAdc());
        At(2001U);
        assert(s_power.timeouts == 1U && s_power.first_failure_valid == 1U);
        assert(s_power.first_failure_sr2 == 0x8100U);
        CLEAR_BIT(PWR->SR2, PWR_SR2_PVMO4);
        At(2002U);
        At(2004U);
        assert(PowerMonitor_CanUseAdc());
    } else {
        assert(s_power.status_gate_mask == PWR_SR2_PVDO);
        assert(s_power.pvm4_enabled == 0U && PowerMonitor_CanUseAdc());
        assert(s_power.blocking_flags == 0U);
    }
    assert(!PowerMonitor_IsQualified()); /* 同源最低门不能替代后续实测VDDA。 */
    PowerMonitor_SetVoltage(3299U, true);
    assert(PowerMonitor_IsQualified());
    PWR->SR2 = PWR_SR2_PVDO;
    At(2010U);
    assert(!PowerMonitor_CanUseAdc() && !PowerMonitor_IsQualified());
    assert((s_power.blocking_flags & PWR_SR2_PVDO) != 0U);
    PWR->SR2 = 0U;
    At(2011U);
    At(2013U);
    assert(PowerMonitor_CanUseAdc());
    CLEAR_BIT(PWR->CR2, PWR_CR2_PVDE);
    At(2014U);
    assert(s_power.config_valid == 0U && !PowerMonitor_CanUseAdc());
    SET_BIT(PWR->CR2, PWR_CR2_PVDE);
    At(2015U);
    At(2017U);
    assert(s_power.config_valid == 1U && PowerMonitor_CanUseAdc());
    if (BOARD_VDDA_INDEPENDENT) {
        CLEAR_BIT(PWR->CR2, PWR_CR2_PVME4);
        At(2018U);
        assert(s_power.config_valid == 0U && !PowerMonitor_CanUseAdc());
    }
    /* SR2=0也是合法故障快照：实测供电未合格而超时，不能以0作“尚未保存”。 */
    now_ms = 0U;
    PWR->SR2 = 0U;
    PowerMonitor_Init();
    At(1U);
    At(3U);
    At(2000U);
    assert(s_power.first_failure_valid == 1U && s_power.first_failure_sr2 == 0U);
    PWR->SR2 = PWR_SR2_PVDO;
    At(2001U);
    assert(s_power.first_failure_sr2 == 0U);
    printf("PASS: power topology %s, CSV 0x8100, separate measured qualification, PVD protection, configuration readback and zero-valued failure evidence\n",
           BOARD_VDDA_INDEPENDENT ? "independent" : "VDD through L9");
    return 0;
}
