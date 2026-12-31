#include "cal_store.h"
#include "mock_flash.h"
#include "mock_runtime.h"
#include "adc_stream.h"
#include "emitter_pwm.h"
#include <assert.h>
#include <string.h>
static struct {uint8_t memory[CAL_STORE_SLOT_SIZE*2U];bool initialized,fail;} s_mockflash;
void MockFlash_Init(void)
{
    if(!s_mockflash.initialized){memset(s_mockflash.memory,0xFF,sizeof(s_mockflash.memory));s_mockflash.initialized=true;}
}
void MockFlash_FailNext(void){s_mockflash.fail=true;}
bool CalFlash_HandleNmi(void){return false;}
bool CalFlash_Read(uint32_t a,void *data,uint32_t n)
{
    assert(a>=CAL_STORE_BASE&&a-CAL_STORE_BASE<=sizeof(s_mockflash.memory)-n);
    memcpy(data,s_mockflash.memory+a-CAL_STORE_BASE,n);return true;
}
bool CalFlash_Erase(uint32_t a)
{
    assert(AdcStream_IsQuiescent()&&s_emitter.enabled==0U);
    if(s_mockflash.fail){s_mockflash.fail=false;return false;}
    memset(s_mockflash.memory+a-CAL_STORE_BASE,0xFF,CAL_STORE_PAGE_SIZE);Mock_HardwareStep(40000U);return true;
}
bool CalFlash_Program(uint32_t a,uint64_t data)
{
    assert(AdcStream_IsQuiescent()&&s_emitter.enabled==0U);
    if(s_mockflash.fail){s_mockflash.fail=false;return false;}
    uint32_t off=a-CAL_STORE_BASE;
    const uint8_t *src=(const uint8_t *)&data;
    for(uint32_t i=0U;i<8U;++i){assert(s_mockflash.memory[off+i]==0xFFU);s_mockflash.memory[off+i]=src[i];}
    Mock_HardwareStep(100U);return true;
}
