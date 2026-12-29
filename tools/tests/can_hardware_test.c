#include "can_raw.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

CAN_TypeDef mock_can;
CAN_HandleTypeDef hcan1 = {.Instance = CAN1};
static uint32_t now_ms;
static uint32_t pending;
static uint32_t rx_available;
static uint32_t sent;
static uint32_t aborted;

uint32_t HAL_GetTick(void) { return now_ms; }
HAL_StatusTypeDef HAL_CAN_ConfigFilter(CAN_HandleTypeDef *can, CAN_FilterTypeDef *filter)
{ (void)can; assert(filter->FilterMaskIdLow == 6U); return HAL_OK; }
HAL_StatusTypeDef HAL_CAN_Start(CAN_HandleTypeDef *can) { (void)can; return HAL_OK; }
HAL_StatusTypeDef HAL_CAN_ActivateNotification(CAN_HandleTypeDef *can, uint32_t mask)
{ (void)can; (void)mask; return HAL_OK; }
uint32_t HAL_CAN_IsTxMessagePending(CAN_HandleTypeDef *can, uint32_t mailbox)
{ (void)can; return (pending & mailbox) != 0U; }
HAL_StatusTypeDef HAL_CAN_AbortTxRequest(CAN_HandleTypeDef *can, uint32_t mailbox)
{ (void)can; pending &= ~mailbox; ++aborted; return HAL_OK; }
uint32_t HAL_CAN_GetTxMailboxesFreeLevel(CAN_HandleTypeDef *can)
{ (void)can; return pending == 7U ? 0U : 1U; }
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
    assert(CanRaw_Init() == BOARD_OK);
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
    puts("PASS: real CAN bounded queues, deferred send, mailbox abort, bus-off expiry, RX overflow");
    return 0;
}
