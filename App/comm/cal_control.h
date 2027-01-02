#ifndef APP_CAL_CONTROL_H
#define APP_CAL_CONTROL_H
#include "can_raw.h"
#define CAL_CONTROL_REQUEST_ID 0x520U
#define CAL_CONTROL_REPLY_ID 0x521U
#define CAL_CONTROL_VERSION 2U
#define CAL_CONTROL_START 0x30U
#define CAL_CONTROL_CANCEL 0x31U
#define CAL_CONTROL_READ 0x32U
#define CAL_CONTROL_SAVE 0x33U
#define CAL_CONTROL_SET_MODE 0x34U
#define CAL_CONTROL_SET_EPOCH 0x35U
#define CAL_CONTROL_GATE_READ 0x36U
/* D2正常时基标记扩展操作码（0x520/0x521大端封装）：
 * 0x40能力查询、0x41准备快照、0x42布防标记、0x43多帧字段读数、
 * 0x44取消、0x45绑定已建立epoch。 */
#define CAL_CONTROL_MARKER_CAPABILITY 0x40U
#define CAL_CONTROL_MARKER_PREPARE 0x41U
#define CAL_CONTROL_MARKER_ARM 0x42U
#define CAL_CONTROL_MARKER_READ 0x43U
#define CAL_CONTROL_MARKER_CANCEL 0x44U
#define CAL_CONTROL_MARKER_BIND 0x45U
#define CAL_CONTROL_LAST CAL_CONTROL_MARKER_BIND
#define CAL_CONTROL_OPCODE_LIMIT 0x4FU
typedef board_result_t (*cal_control_dispatch_t)(uint8_t opcode,uint32_t argument,uint32_t *value);
typedef struct {uint32_t requests,replies,dropped,duplicates,conflicts;} cal_control_metrics_t;
extern volatile cal_control_metrics_t s_control;
void CalControl_Init(cal_control_dispatch_t dispatch);
bool CalControl_OnCan(const can_raw_frame_t *frame);
void CalControl_Service(void);
#endif
