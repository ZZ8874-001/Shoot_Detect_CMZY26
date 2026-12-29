#include "can_raw.h"

typedef struct {
    can_raw_frame_t frame;
    uint32_t queued_ms;
} can_tx_slot_t;

typedef struct {
    can_raw_frame_t rx[BOARD_CAN_QUEUE_SIZE];
    can_tx_slot_t tx[BOARD_CAN_QUEUE_SIZE];
    volatile uint32_t rx_write;
    volatile uint32_t rx_read;
    uint32_t tx_write;
    uint32_t tx_read;
    uint32_t mailbox_started[3];
    bool mailbox_active[3];
    bool mailbox_aborting[3];
    bool initialized;
} can_raw_private_t;
static can_raw_private_t s_can_private;
volatile can_raw_metrics_t s_can;

board_result_t CanRaw_Init(void)
{
    CAN_FilterTypeDef filter = {0};
    filter.FilterBank = 0U;
    filter.FilterMode = CAN_FILTERMODE_IDMASK;
    filter.FilterScale = CAN_FILTERSCALE_32BIT;
    filter.FilterFIFOAssignment = CAN_FILTER_FIFO0;
    filter.FilterMaskIdLow = 6U; /* IDE=0、RTR=0，只接收标准数据帧。 */
    filter.FilterActivation = ENABLE;
    filter.SlaveStartFilterBank = 14U;
    if ((HAL_CAN_ConfigFilter(&hcan1, &filter) != HAL_OK) ||
        (HAL_CAN_Start(&hcan1) != HAL_OK) ||
        (HAL_CAN_ActivateNotification(&hcan1, CAN_IT_RX_FIFO0_MSG_PENDING |
            CAN_IT_RX_FIFO0_OVERRUN | CAN_IT_ERROR | CAN_IT_BUSOFF |
            CAN_IT_LAST_ERROR_CODE | CAN_IT_ERROR_PASSIVE | CAN_IT_ERROR_WARNING) != HAL_OK)) {
        return BOARD_ERROR;
    }
    s_can_private.initialized = true;
    return BOARD_OK;
}

board_result_t CanRaw_Send(const can_raw_frame_t *frame)
{
    uint32_t count;
    if ((frame == NULL) || (frame->id > 0x7FFU) || (frame->dlc > 8U)) return BOARD_INVALID;
    if (!s_can_private.initialized) return BOARD_NOT_READY;
    count = s_can_private.tx_write - s_can_private.tx_read;
    if (count >= BOARD_CAN_QUEUE_SIZE) {
        ++s_can.tx_dropped;
        return BOARD_FULL;
    }
    s_can_private.tx[s_can_private.tx_write % BOARD_CAN_QUEUE_SIZE].frame = *frame;
    s_can_private.tx[s_can_private.tx_write % BOARD_CAN_QUEUE_SIZE].queued_ms = HAL_GetTick();
    ++s_can_private.tx_write;
    if ((count + 1U) > s_can.tx_queue_peak) s_can.tx_queue_peak = count + 1U;
    return BOARD_OK;
}

board_result_t CanRaw_Receive(can_raw_frame_t *frame)
{
    if (frame == NULL) return BOARD_INVALID;
    if (!s_can_private.initialized) return BOARD_NOT_READY;
    if (s_can_private.rx_write == s_can_private.rx_read) return BOARD_BUSY;
    __DMB();
    *frame = s_can_private.rx[s_can_private.rx_read % BOARD_CAN_QUEUE_SIZE];
    __DMB();
    ++s_can_private.rx_read;
    return BOARD_OK;
}

void CanRaw_Service(void)
{
    uint32_t i;
    uint32_t now = HAL_GetTick();
    if (!s_can_private.initialized) return;
    s_can.bus_off = ((CAN1->ESR & CAN_ESR_BOFF) != 0U) ? 1U : 0U;
    for (i = 0U; i < 3U; ++i) {
        uint32_t mailbox = 1UL << i;
        if (!s_can_private.mailbox_active[i]) continue;
        if (HAL_CAN_IsTxMessagePending(&hcan1, mailbox) == 0U) {
            if (!s_can_private.mailbox_aborting[i] &&
                ((CAN1->TSR & (CAN_TSR_TXOK0 << (i * 8U))) != 0U)) {
                ++s_can.tx_frames;
            } else {
                ++s_can.tx_dropped;
            }
            s_can_private.mailbox_active[i] = false;
            s_can_private.mailbox_aborting[i] = false;
            /* TSR 完成位为写1清除，必须在复用邮箱前单独确认。 */
            CAN1->TSR = CAN_TSR_RQCP0 << (i * 8U);
        } else if (!s_can_private.mailbox_aborting[i] &&
                   ((now - s_can_private.mailbox_started[i]) >= BOARD_CAN_TX_TIMEOUT_MS)) {
            /* 不对 TSR 做读改写，避免顺带清掉其他邮箱刚完成的状态。 */
            CAN1->TSR = CAN_TSR_ABRQ0 << (i * 8U);
            s_can_private.mailbox_aborting[i] = true;
            ++s_can.tx_timeouts;
        }
    }
    if (s_can_private.tx_read != s_can_private.tx_write) {
        CAN_TxHeaderTypeDef header = {0};
        uint32_t mailbox;
        can_tx_slot_t *slot = &s_can_private.tx[s_can_private.tx_read % BOARD_CAN_QUEUE_SIZE];
        if ((now - slot->queued_ms) >= BOARD_CAN_TX_TIMEOUT_MS) {
            ++s_can_private.tx_read;
            ++s_can.tx_timeouts;
            ++s_can.tx_dropped;
            return;
        }
        if ((s_can.bus_off != 0U) || (HAL_CAN_GetTxMailboxesFreeLevel(&hcan1) == 0U)) return;
        header.StdId = slot->frame.id;
        header.IDE = CAN_ID_STD;
        header.RTR = CAN_RTR_DATA;
        header.DLC = slot->frame.dlc;
        header.TransmitGlobalTime = DISABLE;
        if (HAL_CAN_AddTxMessage(&hcan1, &header, slot->frame.data, &mailbox) == HAL_OK) {
            for (i = 0U; i < 3U; ++i) {
                if (mailbox == (1UL << i)) {
                    s_can_private.mailbox_active[i] = true;
                    s_can_private.mailbox_aborting[i] = false;
                    s_can_private.mailbox_started[i] = now;
                }
            }
            ++s_can_private.tx_read;
        }
    }
}

void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *can)
{
    uint32_t i;
    if (can->Instance != CAN1) return;
    for (i = 0U; i < 3U; ++i) {
        CAN_RxHeaderTypeDef header;
        can_raw_frame_t frame = {0};
        uint32_t count;
        if (HAL_CAN_GetRxFifoFillLevel(can, CAN_RX_FIFO0) == 0U) break;
        if (HAL_CAN_GetRxMessage(can, CAN_RX_FIFO0, &header, frame.data) != HAL_OK) break;
        if ((header.IDE != CAN_ID_STD) || (header.RTR != CAN_RTR_DATA) || (header.DLC > 8U)) {
            ++s_can.rx_dropped;
            continue;
        }
        frame.id = (uint16_t)header.StdId;
        frame.dlc = (uint8_t)header.DLC;
        frame.tick_ms = HAL_GetTick();
        count = s_can_private.rx_write - s_can_private.rx_read;
        if (count >= BOARD_CAN_QUEUE_SIZE) {
            ++s_can.rx_dropped;
            continue;
        }
        s_can_private.rx[s_can_private.rx_write % BOARD_CAN_QUEUE_SIZE] = frame;
        __DMB();
        ++s_can_private.rx_write;
        ++s_can.rx_frames;
        if ((count + 1U) > s_can.rx_queue_peak) s_can.rx_queue_peak = count + 1U;
    }
}

void HAL_CAN_ErrorCallback(CAN_HandleTypeDef *can)
{
    if (can->Instance == CAN1) {
        s_can.last_error = HAL_CAN_GetError(can);
        if ((s_can.last_error & HAL_CAN_ERROR_RX_FOV0) != 0U) ++s_can.rx_dropped;
        ++s_can.errors;
        can->ErrorCode = HAL_CAN_ERROR_NONE;
    }
}
