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
extern volatile uint32_t s_can_rx_frames;
extern volatile uint32_t s_can_tx_frames;
extern volatile uint32_t s_can_rx_dropped;
extern volatile uint32_t s_can_tx_dropped;
extern volatile uint32_t s_can_errors;
extern volatile uint32_t s_can_last_error;
extern volatile uint32_t s_can_bus_off;
extern volatile uint32_t s_can_tx_timeouts;
extern volatile uint32_t s_can_rx_queue_peak;
extern volatile uint32_t s_can_tx_queue_peak;

#endif
