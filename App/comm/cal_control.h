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
typedef board_result_t (*cal_control_dispatch_t)(uint8_t opcode,uint32_t argument,uint32_t *value);
typedef struct {uint32_t requests,replies,dropped,duplicates,conflicts;} cal_control_metrics_t;
extern volatile cal_control_metrics_t s_control;
void CalControl_Init(cal_control_dispatch_t dispatch);
bool CalControl_OnCan(const can_raw_frame_t *frame);
void CalControl_Service(void);
#endif
