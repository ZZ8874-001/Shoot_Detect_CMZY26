#include "cal_control.h"
#include <string.h>
#define CONTROL_DEPTH 8U
static struct {
    cal_control_dispatch_t dispatch;
    can_raw_frame_t response[CONTROL_DEPTH];
    struct {uint16_t seq;uint8_t opcode;uint32_t argument;can_raw_frame_t reply;bool valid;} cache[CONTROL_DEPTH];
    uint32_t read,write,next_cache;
} s_control_private;
volatile cal_control_metrics_t s_control;
void CalControl_Init(cal_control_dispatch_t dispatch)
{
    memset(&s_control_private,0,sizeof(s_control_private));
    s_control=(cal_control_metrics_t){0};s_control_private.dispatch=dispatch;
}
static uint8_t Control_Result(board_result_t result)
{
    switch(result){case BOARD_OK:return 0U;case BOARD_INVALID:return 3U;case BOARD_BUSY:return 4U;
        case BOARD_NOT_READY:return 5U;case BOARD_EXPIRED:return 6U;case BOARD_CONFLICT:return 7U;
        default:return 8U;}
}
static bool Control_IsQuery(uint8_t opcode)
{
    return opcode==CAL_CONTROL_READ||opcode==CAL_CONTROL_GATE_READ||
           opcode==CAL_CONTROL_MARKER_CAPABILITY||opcode==CAL_CONTROL_MARKER_READ;
}
static bool Control_IsDefined(uint8_t opcode)
{
    return (opcode>=CAL_CONTROL_START&&opcode<=CAL_CONTROL_GATE_READ)||
           (opcode>=CAL_CONTROL_MARKER_CAPABILITY&&opcode<=CAL_CONTROL_MARKER_BIND);
}
bool CalControl_OnCan(const can_raw_frame_t *f)
{
    if(f==NULL||f->id!=CAL_CONTROL_REQUEST_ID||f->dlc<2U||f->data[1]<CAL_CONTROL_START||
       f->data[1]>CAL_CONTROL_OPCODE_LIMIT)
        return false;
    ++s_control.requests;
    if(s_control_private.write-s_control_private.read>=CONTROL_DEPTH){++s_control.dropped;return true;}
    if(f->dlc!=8U){++s_control.dropped;return true;}
    uint16_t seq=(uint16_t)(((uint16_t)f->data[2]<<8U)|f->data[3]);
    uint32_t argument=((uint32_t)f->data[4]<<24U)|((uint32_t)f->data[5]<<16U)|
                      ((uint32_t)f->data[6]<<8U)|f->data[7];
    uint8_t opcode=f->data[1];
    can_raw_frame_t reply={.id=CAL_CONTROL_REPLY_ID,.dlc=8U,.data={(uint8_t)(seq>>8U),(uint8_t)seq,opcode,0U}};
    if(f->data[0]!=CAL_CONTROL_VERSION)reply.data[3]=1U;
    else if(!Control_IsDefined(opcode))reply.data[3]=2U;
    else if(seq==0U)reply.data[3]=3U;
    else {
        if(!Control_IsQuery(opcode))for(uint32_t i=0U;i<CONTROL_DEPTH;++i) {
            if(s_control_private.cache[i].valid&&s_control_private.cache[i].seq==seq) {
                if(s_control_private.cache[i].opcode==opcode&&s_control_private.cache[i].argument==argument) {
                    reply=s_control_private.cache[i].reply;++s_control.duplicates;
                } else {reply.data[3]=7U;++s_control.conflicts;}
                s_control_private.response[s_control_private.write++%CONTROL_DEPTH]=reply;return true;
            }
        }
        uint32_t value=0U;
        board_result_t result=s_control_private.dispatch!=NULL?s_control_private.dispatch(opcode,argument,&value):BOARD_NOT_READY;
        reply.data[3]=Control_Result(result);
        if(result==BOARD_OK)for(uint32_t i=0U;i<4U;++i)reply.data[4U+i]=(uint8_t)(value>>(24U-i*8U));
        if(!Control_IsQuery(opcode)) {
            uint32_t i=s_control_private.next_cache++%CONTROL_DEPTH;
            s_control_private.cache[i].seq=seq;s_control_private.cache[i].opcode=opcode;
            s_control_private.cache[i].argument=argument;s_control_private.cache[i].reply=reply;
            s_control_private.cache[i].valid=true;
        }
    }
    s_control_private.response[s_control_private.write++%CONTROL_DEPTH]=reply;return true;
}
void CalControl_Service(void)
{
    if(s_control_private.read!=s_control_private.write &&
       CanRaw_Send(&s_control_private.response[s_control_private.read%CONTROL_DEPTH])==BOARD_OK) {
        ++s_control_private.read;++s_control.replies;
    }
}
