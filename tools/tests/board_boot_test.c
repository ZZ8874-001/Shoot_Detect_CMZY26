#include "board.h"
#include <assert.h>
#include <stdio.h>

RCC_TypeDef mock_rcc;
GPIO_TypeDef mock_gpioa;
DBGMCU_TypeDef mock_dbgmcu;
FLASH_TypeDef mock_flash;
PWR_TypeDef mock_pwr;
ADC_TypeDef mock_adc;
CAN_TypeDef mock_can;
CAN_HandleTypeDef hcan1={.Instance=CAN1};
uint16_t mock_factory_vref=1500U;

int main(void)
{
    RCC->CSR=0x08000000U;DBGMCU->IDCODE=0x10016435U;FLASH->OPTR=0x1234U;
    GPIOA->MODER=UINT32_MAX;GPIOA->OTYPER=UINT32_MAX;
    Board_EarlyInit();
    assert(s_board.reset_csr==0x08000000U&&s_board.revision_id==0x10016435U&&s_board.flash_optr==0x1234U);
    assert(((GPIOA->MODER>>12)&3U)==1U&&((GPIOA->MODER>>16)&15U)==5U);
    assert((GPIOA->OTYPER&(GPIO_PIN_6|GPIO_PIN_8|GPIO_PIN_9))==0U);
    Board_EmitterPinAlternate();Board_PulsePinsAlternate();
    assert(((GPIOA->MODER>>12)&3U)==2U&&((GPIOA->MODER>>16)&15U)==10U);
    assert(((GPIOA->AFR[0]>>24)&15U)==14U&&(GPIOA->AFR[1]&255U)==17U);
    Board_EmitterPinLow();assert(GPIOA->BSRR==(GPIO_PIN_6<<16));
    Board_BootMark(BOARD_BOOT_CLOCK);assert(!Board_HandleInitFailure());
    assert(s_board.failure_stage==BOARD_BOOT_CLOCK);
    Board_BootMark(BOARD_BOOT_ADC);assert(!Board_HandleInitFailure());
    Board_BootMark(BOARD_BOOT_CAN);CAN1->IER=UINT32_MAX;hcan1.ErrorCode=0x20000U;
    assert(Board_HandleInitFailure());
    assert(CAN1->IER==0U&&(CAN1->MCR&CAN_MCR_INRQ)!=0U);
    assert(((GPIOA->MODER>>24)&3U)==1U&&GPIOA->BSRR==GPIO_PIN_12);
    Board_BootComplete(BOARD_BOOT_CAN);assert((s_board.completed_mask&(1UL<<BOARD_BOOT_CAN))==0U);
    Board_BootMark(BOARD_BOOT_TIM1);Board_BootComplete(BOARD_BOOT_TIM1);
    assert((s_board.completed_mask&(1UL<<BOARD_BOOT_TIM1))!=0U);
    assert(Board_VrefintCalibration()==1500U);
    puts("PASS: real early GPIO/reset capture, boot-stage evidence, only CAN MX failure can return, TX recessive state");
    return 0;
}
