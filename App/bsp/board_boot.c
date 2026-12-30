#include "board.h"
#include "stm32l4xx_ll_adc.h"

volatile board_boot_metrics_t s_board;

static void Board_PinLow(uint32_t pin, uint32_t shift)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    GPIOA->BSRR = pin << 16;
    CLEAR_BIT(GPIOA->OTYPER, pin);
    MODIFY_REG(GPIOA->PUPDR, 3UL << shift, 2UL << shift);
    MODIFY_REG(GPIOA->OSPEEDR, 3UL << shift, 0U);
    MODIFY_REG(GPIOA->MODER, 3UL << shift, 1UL << shift);
}

void Board_EmitterPinLow(void)
{
    Board_PinLow(GPIO_PIN_6, 12U);
}
void Board_PulsePinsLow(void)
{
    Board_PinLow(GPIO_PIN_8, 16U);
    Board_PinLow(GPIO_PIN_9, 18U);
}

void Board_EmitterPinAlternate(void)
{
    MODIFY_REG(GPIOA->AFR[0], 15UL << 24, 14UL << 24);
    MODIFY_REG(GPIOA->MODER, 3UL << 12, 2UL << 12);
}

void Board_PulsePinsAlternate(void)
{
    MODIFY_REG(GPIOA->AFR[1], 255UL, 17UL);
    MODIFY_REG(GPIOA->MODER, (3UL << 16) | (3UL << 18), (2UL << 16) | (2UL << 18));
}

void Board_EarlyInit(void)
{
    s_board.early_valid = 1U;
    s_board.reset_csr = RCC->CSR;
    s_board.revision_id = DBGMCU->IDCODE;
    s_board.flash_optr = FLASH->OPTR;
    Board_BootMark(BOARD_BOOT_RESET);
    Board_EmitterPinLow();
    Board_PulsePinsLow();
}

void Board_BootMark(board_boot_stage_t stage)
{
    s_board.stage = (uint32_t)stage;
}
void Board_BootComplete(board_boot_stage_t stage)
{
    if ((s_board.failed_mask & (1UL << (uint32_t)stage)) == 0U)
        s_board.completed_mask |= 1UL << (uint32_t)stage;
}

bool Board_HandleInitFailure(void)
{
    ++s_board.failures;
    s_board.failed_mask |= 1UL << s_board.stage;
    if (s_board.failure_stage == 0U) {
        s_board.failure_stage = s_board.stage;
        s_board.failure_rcc_csr = RCC->CSR;
        s_board.failure_pwr_sr2 = PWR->SR2;
        s_board.failure_adc_cr = ADC1->CR;
        s_board.failure_adc_isr = ADC1->ISR;
        s_board.failure_can_error = hcan1.ErrorCode;
        s_board.failure_can_state = (uint32_t)hcan1.State;
        if (hcan1.Instance == CAN1) {
            s_board.failure_can_mcr = CAN1->MCR;
            s_board.failure_can_msr = CAN1->MSR;
        }
    }
    /* 仅这一明确标记的可选模块可以返回；不放宽其它Error_Handler调用。 */
    if ((s_board.stage == BOARD_BOOT_CAN) && (hcan1.Instance == CAN1)) {
        CAN1->IER = 0U;
        SET_BIT(CAN1->MCR, CAN_MCR_INRQ);
        __HAL_RCC_GPIOA_CLK_ENABLE();
        GPIOA->BSRR = GPIO_PIN_12;
        CLEAR_BIT(GPIOA->OTYPER, GPIO_PIN_12);
        MODIFY_REG(GPIOA->MODER, 3UL << 24, 1UL << 24);
        return true;
    }
    return false;
}

uint32_t Board_VrefintCalibration(void)
{
    return *VREFINT_CAL_ADDR;
}
void Board_ResetAdc(void)
{
    __HAL_RCC_ADC_FORCE_RESET();
    __HAL_RCC_ADC_RELEASE_RESET();
    __HAL_RCC_ADC_CLK_ENABLE();
}
