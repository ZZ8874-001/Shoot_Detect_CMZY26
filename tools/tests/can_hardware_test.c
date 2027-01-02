#include "can_raw.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

CAN_TypeDef mock_can;
GPIO_TypeDef mock_gpioa;
CAN_HandleTypeDef hcan1 = {.Instance = CAN1};
static uint32_t now_ms;
static uint32_t pending;
static uint32_t rx_available;
static uint32_t sent;
static uint32_t aborted;
static HAL_StatusTypeDef filter_status = HAL_OK;
static HAL_StatusTypeDef notify_status = HAL_OK;
static uint32_t filter_calls;
static uint32_t notify_calls;
static uint32_t blocking_start_calls;

uint32_t HAL_GetTick(void) { return now_ms; }
HAL_StatusTypeDef HAL_CAN_ConfigFilter(CAN_HandleTypeDef *can, CAN_FilterTypeDef *filter)
{
    (void)can;
    ++filter_calls;
    assert(filter->FilterMaskIdLow == 6U);
    assert(filter->FilterIdHigh == (BOARD_CAN_COMMAND_ID << 5U));
    assert(filter->FilterMaskIdHigh == (0x7FFU << 5U));
    return filter_status;
}
HAL_StatusTypeDef HAL_CAN_Start(CAN_HandleTypeDef *can)
{ (void)can; ++blocking_start_calls; return HAL_ERROR; }
HAL_StatusTypeDef HAL_CAN_ActivateNotification(CAN_HandleTypeDef *can, uint32_t mask)
{
    assert(can->State == HAL_CAN_STATE_LISTENING);
    ++notify_calls;
    if (notify_status == HAL_OK) CAN1->IER = mask;
    return notify_status;
}
uint32_t HAL_CAN_IsTxMessagePending(CAN_HandleTypeDef *can, uint32_t mailbox)
{ (void)can; return (pending & mailbox) != 0U; }
HAL_StatusTypeDef HAL_CAN_AbortTxRequest(CAN_HandleTypeDef *can, uint32_t mailbox)
{ (void)can; pending &= ~mailbox; ++aborted; return HAL_OK; }
uint32_t HAL_CAN_GetTxMailboxesFreeLevel(CAN_HandleTypeDef *can)
{
    uint32_t used = 0U;
    (void)can;
    for (uint32_t i = 0U; i < 3U; ++i) if ((pending & (1UL << i)) != 0U) ++used;
    return 3U - used;
}
HAL_StatusTypeDef HAL_CAN_AddTxMessage(CAN_HandleTypeDef *can, CAN_TxHeaderTypeDef *header, const uint8_t data[], uint32_t *mailbox)
{
    uint32_t i;
    (void)can;
    assert(header->StdId == 0x123U && header->DLC == 1U && data[0] == 42U);
    for (i = 0U; i < 3U; ++i) {
        if ((pending & (1UL << i)) == 0U) {
            *mailbox = 1UL << i;
            pending |= *mailbox;
            ++sent;
            return HAL_OK;
        }
    }
    return HAL_BUSY;
}
uint32_t HAL_CAN_GetRxFifoFillLevel(CAN_HandleTypeDef *can, uint32_t fifo)
{ (void)can; (void)fifo; return rx_available; }
HAL_StatusTypeDef HAL_CAN_GetRxMessage(CAN_HandleTypeDef *can, uint32_t fifo, CAN_RxHeaderTypeDef *header, uint8_t data[])
{
    (void)can; (void)fifo;
    assert(rx_available != 0U);
    --rx_available;
    memset(header, 0, sizeof(*header));
    header->StdId = 0x123U;
    header->DLC = 1U;
    data[0] = 42U;
    return HAL_OK;
}
uint32_t HAL_CAN_GetError(CAN_HandleTypeDef *can) { return can->ErrorCode; }
void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *can);

int main(void)
{
    can_raw_frame_t frame = {.id = 0x123U, .dlc = 1U, .data = {42U}};
    uint32_t i;
    assert(CanRaw_Init() == BOARD_ERROR);
    assert(s_can.startup_state == CAN_RAW_FAILED &&
           s_can.startup_error == CAN_RAW_START_ERROR_HAL_STATE && filter_calls == 0U);
    hcan1.State = HAL_CAN_STATE_READY;
    filter_status = HAL_ERROR;
    assert(CanRaw_Init() == BOARD_ERROR);
    assert(s_can.startup_error == CAN_RAW_START_ERROR_FILTER &&
           s_can.failure_stage == CAN_RAW_STAGE_FILTER && s_can.failure_hal_error == 0U);
    filter_status = HAL_OK;
    notify_status = HAL_ERROR;
    assert(CanRaw_Init() == BOARD_OK);
    CanRaw_Service();
    assert(s_can.startup_state == CAN_RAW_FAILED &&
           s_can.startup_error == CAN_RAW_START_ERROR_NOTIFY && !CanRaw_IsReady());
    notify_status = HAL_OK;
    hcan1.State = HAL_CAN_STATE_READY;
    CAN1->MCR = CAN_MCR_INRQ | CAN_MCR_SLEEP;
    CAN1->MSR = CAN_MSR_INAK;
    assert(CanRaw_Init() == BOARD_OK);
    assert(s_can.startup_state == CAN_RAW_WAIT_SYNC && !CanRaw_IsReady());
    assert((CAN1->MCR & (CAN_MCR_INRQ | CAN_MCR_SLEEP)) == 0U);
    assert(CanRaw_Send(&frame) == BOARD_NOT_READY);
    now_ms = 25U; /* 超过旧HAL的10 ms，仍应仅等待、不阻塞、不永久故障。 */
    CanRaw_Service();
    assert(now_ms == 25U && s_can.startup_state == CAN_RAW_WAIT_SYNC);
    assert(hcan1.ErrorCode == 0U && hcan1.State == HAL_CAN_STATE_READY);
    assert(s_can.startup_state == CAN_RAW_WAIT_SYNC && !CanRaw_IsReady());
    now_ms = BOARD_CAN_START_TIMEOUT_MS;
    CanRaw_Service();
    assert(s_can.startup_state == CAN_RAW_FAILED && s_can.startup_timeouts == 1U);
    assert(s_can.failure_stage == CAN_RAW_STAGE_SYNC && s_can.failure_error == CAN_RAW_START_ERROR_SYNC_TIMEOUT);
    assert(s_can.failure_hal_status == HAL_TIMEOUT && s_can.failure_hal_error == 0U);
    CanRaw_Service();
    assert(s_can.startup_timeouts == 1U && !CanRaw_IsReady());
    mock_gpioa.IDR = GPIO_PIN_11;
    CAN1->MSR = 0U; /* 供电/RX/总线条件随后恢复，无需MCU软复位。 */
    now_ms += 20U;
    CanRaw_Service();
    assert(CanRaw_IsReady() && s_can.startup_state == CAN_RAW_READY);
    assert(s_can.startup_elapsed_ms == BOARD_CAN_START_TIMEOUT_MS + 20U);
    assert(s_can.startup_error == CAN_RAW_START_ERROR_NONE);
    assert(s_can.failure_error == CAN_RAW_START_ERROR_SYNC_TIMEOUT);
    assert(blocking_start_calls == 0U && notify_calls == 2U);
    assert(CanRaw_Init() == BOARD_BUSY);
    now_ms = 0U; /* 后续队列测试使用独立相对时间。 */
    assert(CanRaw_Send(&frame) == BOARD_OK);
    assert(sent == 0U); /* 入队接口不在调用者上下文发送。 */
    CanRaw_Service();
    assert(sent == 1U);
    now_ms = 100U;
    CanRaw_Service();
    assert((CAN1->TSR & CAN_TSR_ABRQ0) != 0U);
    pending = 0U;
    ++aborted;
    assert(aborted == 1U && s_can.tx_timeouts == 1U);
    CanRaw_Service();
    assert(s_can.tx_dropped == 1U);
    CAN1->ESR = CAN_ESR_BOFF;
    for (i = 0U; i < 16U; ++i) assert(CanRaw_Send(&frame) == BOARD_OK);
    assert(CanRaw_Send(&frame) == BOARD_FULL);
    now_ms = 200U;
    for (i = 0U; i < 16U; ++i) CanRaw_Service();
    assert(s_can.tx_timeouts == 17U && s_can.tx_dropped == 18U);
    for (i = 0U; i < 20U; ++i) {
        rx_available = 1U;
        HAL_CAN_RxFifo0MsgPendingCallback(&hcan1);
    }
    assert(s_can.rx_frames == 16U && s_can.rx_dropped == 4U);
    for (i = 0U; i < 16U; ++i) {
        assert(CanRaw_Receive(&frame) == BOARD_OK);
        assert(frame.id == 0x123U && frame.data[0] == 42U);
    }
    assert(CanRaw_Receive(&frame) == BOARD_BUSY);
    CAN1->ESR = 0U;
    assert(CanRaw_Send(&frame) == BOARD_OK);
    CanRaw_Service();
    pending = 0U;
    CAN1->TSR = CAN_TSR_RQCP0 | CAN_TSR_TXOK0;
    CanRaw_Service();
    assert(s_can.tx_frames == 1U && CAN1->TSR == CAN_TSR_RQCP0);
    /* 维护中止：清软件TX队列并请求中止硬件邮箱，Service确认后TxIdle。 */
    CAN1->ESR = 0U;
    now_ms = 300U;
    uint32_t dropped_before = s_can.tx_dropped;
    aborted = 0U;
    for (i = 0U; i < 3U; ++i) assert(CanRaw_Send(&frame) == BOARD_OK);
    CanRaw_Service();
    assert(pending == 1U && !CanRaw_TxIdle());
    CanRaw_MaintenanceAbort();
    assert(pending == 0U && aborted == 1U);
    assert(s_can.tx_dropped == dropped_before + 2U);
    assert(!CanRaw_TxIdle());
    CanRaw_Service();
    assert(CanRaw_TxIdle());
    assert(s_can.tx_dropped == dropped_before + 3U);
    puts("PASS: real CAN delayed startup without blocking, stage failures, timeout recovery, queues, abort, maintenance TX clear, bus-off expiry");
    return 0;
}
