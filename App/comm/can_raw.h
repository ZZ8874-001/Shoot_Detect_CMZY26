#ifndef APP_CAN_RAW_H
#define APP_CAN_RAW_H

#include "board.h"

typedef struct {
    uint16_t id;
    uint8_t dlc;
    uint8_t data[8];
    uint32_t tick_ms;
} can_raw_frame_t;

board_result_t CanRaw_Init(void);
board_result_t CanRaw_Send(const can_raw_frame_t *frame);
board_result_t CanRaw_Receive(can_raw_frame_t *frame);
void CanRaw_Service(void);
typedef struct {
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t rx_dropped;
    uint32_t tx_dropped;
    uint32_t errors;
    uint32_t last_error;
    uint32_t bus_off;
    uint32_t tx_timeouts;
    uint32_t rx_queue_peak;
    uint32_t tx_queue_peak;
} can_raw_metrics_t;

extern volatile can_raw_metrics_t s_can;

#endif
