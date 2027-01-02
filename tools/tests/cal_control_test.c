#include "cal_control.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint32_t calls,sent;
static bool tx_blocked;
static can_raw_frame_t last;
board_result_t CanRaw_Send(const can_raw_frame_t *f)
{
    if(tx_blocked)return BOARD_BUSY;
    last=*f;++sent;return BOARD_OK;
}
static board_result_t Dispatch(uint8_t op,uint32_t argument,uint32_t *value)
{
    ++calls;*value=UINT32_C(0x12345678);
    if(op==CAL_CONTROL_START&&argument!=1U)return BOARD_INVALID;
    if(op==CAL_CONTROL_CANCEL&&argument!=7U)return BOARD_EXPIRED;
    return BOARD_OK;
}
static can_raw_frame_t Frame(uint8_t op,uint16_t seq,uint32_t arg)
{
    can_raw_frame_t f={.id=CAL_CONTROL_REQUEST_ID,.dlc=8U,.data={2U,op,(uint8_t)(seq>>8U),(uint8_t)seq}};
    for(uint32_t i=0U;i<4U;++i)f.data[4U+i]=(uint8_t)(arg>>(24U-i*8U));
    return f;
}
int main(void)
{
    CalControl_Init(Dispatch);
    can_raw_frame_t f=Frame(CAL_CONTROL_START,1U,1U);
    assert(CalControl_OnCan(&f)&&calls==1U);CalControl_Service();
    assert(sent==1U&&last.id==0x521U&&last.data[0]==0U&&last.data[1]==1U&&last.data[3]==0U);
    assert(last.data[4]==0x12U&&last.data[7]==0x78U);
    assert(CalControl_OnCan(&f)&&calls==1U);CalControl_Service();assert(s_control.duplicates==1U);
    f.data[7]=2U;assert(CalControl_OnCan(&f)&&calls==1U);CalControl_Service();assert(last.data[3]==7U);
    f=Frame(CAL_CONTROL_CANCEL,2U,999U);CalControl_OnCan(&f);CalControl_Service();assert(last.data[3]==6U);
    f=Frame(CAL_CONTROL_READ,3U,0U);f.data[0]=1U;uint32_t before=calls;
    CalControl_OnCan(&f);CalControl_Service();assert(last.data[3]==1U&&calls==before);
    f=Frame(0x3FU,4U,0U);CalControl_OnCan(&f);CalControl_Service();assert(last.data[3]==2U&&calls==before);
    f=Frame(CAL_CONTROL_START,0U,1U);CalControl_OnCan(&f);CalControl_Service();assert(last.data[3]==3U);
    f=Frame(0x20U,1U,42U);assert(!CalControl_OnCan(&f)); /* 时基探测不能被新模块抢走 */
    f=Frame(CAL_CONTROL_START,10U,1U);f.dlc=7U;CalControl_OnCan(&f);assert(calls==before);
    before=calls;
    f=Frame(CAL_CONTROL_SET_MODE,31U,2U);
    assert(CalControl_OnCan(&f)&&calls==before+1U);CalControl_Service();
    assert(last.data[2]==CAL_CONTROL_SET_MODE&&last.data[3]==0U);
    f=Frame(CAL_CONTROL_SET_EPOCH,32U,123U);
    assert(CalControl_OnCan(&f)&&calls==before+2U);CalControl_Service();
    assert(last.data[2]==CAL_CONTROL_SET_EPOCH&&last.data[3]==0U);
    /* 0x36为查询：每次执行，不进入状态修改去重缓存。 */
    f=Frame(CAL_CONTROL_GATE_READ,33U,0x010U);
    assert(CalControl_OnCan(&f)&&calls==before+3U);CalControl_Service();
    assert(last.data[2]==CAL_CONTROL_GATE_READ&&last.data[3]==0U);
    assert(CalControl_OnCan(&f)&&calls==before+4U);CalControl_Service();
    assert(last.data[2]==CAL_CONTROL_GATE_READ&&last.data[3]==0U);
    f=Frame(0x37U,34U,0U);CalControl_OnCan(&f);CalControl_Service();
    assert(last.data[3]==2U&&calls==before+4U);
    tx_blocked=true;
    for(uint16_t i=10U;i<18U;++i){f=Frame(CAL_CONTROL_READ,i,0U);CalControl_OnCan(&f);CalControl_Service();}
    before=calls;f=Frame(CAL_CONTROL_SAVE,20U,7U);CalControl_OnCan(&f);
    assert(calls==before&&s_control.dropped==2U);
    tx_blocked=false;for(uint32_t i=0U;i<8U;++i)CalControl_Service();
    assert(CalControl_OnCan(&f)&&calls==before+1U);
    CalControl_Service();assert(last.data[2]==CAL_CONTROL_SAVE&&last.data[3]==0U);
    puts("PASS: calibration CAN dispatch, endian replies, dedup/conflict, malformed/version/opcode, timestamp coexistence and bounded TX");
    return 0;
}
