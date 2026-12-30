#ifndef APP_CAN_RAW_H
#define APP_CAN_RAW_H

#include "board.h"

typedef struct {
    uint16_t id;
    uint8_t dlc;
    uint8_t data[8];
    uint32_t tick_ms;
} can_raw_frame_t;

typedef enum {
    CAN_RAW_IDLE = 0,
    CAN_RAW_WAIT_SYNC,
    CAN_RAW_READY,
    CAN_RAW_FAILED
} can_raw_startup_state_t;

typedef enum {
    CAN_RAW_STAGE_NONE = 0,
    CAN_RAW_STAGE_FILTER,
    CAN_RAW_STAGE_SYNC,
    CAN_RAW_STAGE_NOTIFY,
    CAN_RAW_STAGE_READY
} can_raw_startup_stage_t;

typedef enum {
    CAN_RAW_START_ERROR_NONE = 0,
    CAN_RAW_START_ERROR_HAL_STATE,
    CAN_RAW_START_ERROR_FILTER,
    CAN_RAW_START_ERROR_SYNC_TIMEOUT,
    CAN_RAW_START_ERROR_NOTIFY
} can_raw_startup_error_t;

/* BOARD_OK表示启动请求已受理；Service异步完成后IsReady才为true。 */
board_result_t CanRaw_Init(void);
board_result_t CanRaw_Send(const can_raw_frame_t *frame);
board_result_t CanRaw_Receive(can_raw_frame_t *frame);
void CanRaw_Service(void);
bool CanRaw_IsReady(void);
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
    uint32_t startup_state;
    uint32_t startup_stage;
    uint32_t startup_error;
    uint32_t startup_attempts;
    uint32_t startup_timeouts;
    uint32_t startup_elapsed_ms;
    uint32_t startup_hal_status;
    uint32_t startup_hal_error;
    uint32_t startup_hal_state;
    uint32_t startup_mcr;
    uint32_t startup_msr;
    uint32_t startup_esr;
    uint32_t startup_rx_high;
    uint32_t failure_stage;
    uint32_t failure_hal_status;
    uint32_t failure_hal_error;
    uint32_t failure_hal_state;
    uint32_t failure_mcr;
    uint32_t failure_msr;
    uint32_t failure_esr;
    uint32_t failure_rx_high;
} can_raw_metrics_t;

extern volatile can_raw_metrics_t s_can;

#endif
