#include "cal_store.h"
#include "board.h"
#include "adc_stream.h"
#include "emitter_pwm.h"
#include "power_monitor.h"
#include "pulse_out.h"
#include <string.h>

static struct { volatile uint32_t reading, address, bad, ecc_errors; } s_calflash;
_Static_assert(FLASH_PAGE_SIZE==CAL_STORE_PAGE_SIZE,"L432 erase geometry changed");

static bool Flash_Range(uint32_t address,uint32_t size)
{
    return address>=CAL_STORE_BASE && size<=2U*CAL_STORE_SLOT_SIZE &&
           address-CAL_STORE_BASE<=2U*CAL_STORE_SLOT_SIZE-size;
}
static bool Flash_WriteAllowed(void)
{
    return AdcStream_IsQuiescent()&&PowerMonitor_IsQualified()&&!EmitterPwm_IsEnabled()&&
        s_emitter.enabled==0U&&PulseOut_IsIdle()&&(PWR->SR2&PWR_SR2_PVDO)==0U;
}
bool CalFlash_HandleNmi(void)
{
    uint32_t ecc=FLASH->ECCR;
    if((ecc&FLASH_ECCR_ECCD)==0U || (ecc&FLASH_ECCR_SYSF_ECC)!=0U || s_calflash.reading==0U)
        return false;
    uint32_t address=FLASH_BASE+(ecc&FLASH_ECCR_ADDR_ECC);
    if(!Flash_Range(address,8U)||(address&~7U)!=(s_calflash.address&~7U))return false;
    s_calflash.bad=1U;++s_calflash.ecc_errors;
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ECCD|FLASH_FLAG_ECCC);
    return true; /* 只吞本模块正在读取的数据区ECC；不写坏字、不吞其它NMI。 */
}
bool CalFlash_Read(uint32_t address,void *data,uint32_t size)
{
    if(data==NULL || !Flash_Range(address,size) || (address&3U)!=0U)return false;
    uint8_t *out=data;
    s_calflash.bad=0U;
    for(uint32_t offset=0U;offset<size;offset+=4U) {
        s_calflash.address=address+offset;s_calflash.reading=1U;__DMB();
        uint32_t value=*(const volatile uint32_t *)(uintptr_t)(address+offset);
        __DMB();s_calflash.reading=0U;
        if((FLASH->ECCR&FLASH_ECCR_ECCC)!=0U) {
            s_calflash.bad=1U;++s_calflash.ecc_errors;__HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ECCC);
        }
        if(s_calflash.bad)return false;
        uint32_t bytes=size-offset; if(bytes>4U)bytes=4U;
        memcpy(out+offset,&value,bytes);
    }
    return true;
}
bool CalFlash_Erase(uint32_t address)
{
    if(!Flash_Range(address,CAL_STORE_PAGE_SIZE)||(address%CAL_STORE_PAGE_SIZE)!=0U||!Flash_WriteAllowed())return false;
    FLASH_EraseInitTypeDef erase={.TypeErase=FLASH_TYPEERASE_PAGES,.Banks=FLASH_BANK_1,
        .Page=(address-FLASH_BASE)/FLASH_PAGE_SIZE,.NbPages=1U};
    uint32_t error=0U;
    if(HAL_FLASH_Unlock()!=HAL_OK)return false;
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);
    HAL_StatusTypeDef result=HAL_FLASHEx_Erase(&erase,&error);
    (void)HAL_FLASH_Lock();
    return result==HAL_OK;
}
bool CalFlash_Program(uint32_t address,uint64_t data)
{
    if(!Flash_Range(address,8U)||(address&7U)!=0U||!Flash_WriteAllowed())return false;
    if(HAL_FLASH_Unlock()!=HAL_OK)return false;
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);
    HAL_StatusTypeDef result=HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,address,data);
    (void)HAL_FLASH_Lock();
    return result==HAL_OK;
}
