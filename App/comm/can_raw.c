#include "can_raw.h"

typedef struct {
    can_raw_frame_t frame;
    uint32_t queued_ms;
} can_tx_slot_t;

static can_raw_frame_t s_rx[BOARD_CAN_QUEUE_SIZE];
static can_tx_slot_t s_tx[BOARD_CAN_QUEUE_SIZE];
static volatile uint32_t s_rx_write;
static volatile uint32_t s_rx_read;
static uint32_t s_tx_write;
static uint32_t s_tx_read;
static uint32_t s_mailbox_started[3];
static bool s_mailbox_active[3];
static bool s_mailbox_aborting[3];
static bool s_initialized;
volatile uint32_t s_can_rx_frames;
volatile uint32_t s_can_tx_frames;
volatile uint32_t s_can_rx_dropped;
volatile uint32_t s_can_tx_dropped;
volatile uint32_t s_can_errors;
volatile uint32_t s_can_last_error;
volatile uint32_t s_can_bus_off;
volatile uint32_t s_can_tx_timeouts;
volatile uint32_t s_can_rx_queue_peak;
volatile uint32_t s_can_tx_queue_peak;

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
    s_initialized = true;
    return BOARD_OK;
}

board_result_t CanRaw_Send(const can_raw_frame_t *frame)
{
    uint32_t count;
    if ((frame == NULL) || (frame->id > 0x7FFU) || (frame->dlc > 8U)) return BOARD_INVALID;
    if (!s_initialized) return BOARD_NOT_READY;
    count = s_tx_write - s_tx_read;
    if (count >= BOARD_CAN_QUEUE_SIZE) {
        ++s_can_tx_dropped;
        return BOARD_FULL;
    }
    s_tx[s_tx_write % BOARD_CAN_QUEUE_SIZE].frame = *frame;
    s_tx[s_tx_write % BOARD_CAN_QUEUE_SIZE].queued_ms = HAL_GetTick();
    ++s_tx_write;
    if ((count + 1U) > s_can_tx_queue_peak) s_can_tx_queue_peak = count + 1U;
    return BOARD_OK;
}

board_result_t CanRaw_Receive(can_raw_frame_t *frame)
{
    if (frame == NULL) return BOARD_INVALID;
    if (!s_initialized) return BOARD_NOT_READY;
    if (s_rx_write == s_rx_read) return BOARD_BUSY;
    __DMB();
    *frame = s_rx[s_rx_read % BOARD_CAN_QUEUE_SIZE];
    __DMB();
    ++s_rx_read;
    return BOARD_OK;
}

void CanRaw_Service(void)
{
    uint32_t i;
    uint32_t now = HAL_GetTick();
    if (!s_initialized) return;
    s_can_bus_off = ((CAN1->ESR & CAN_ESR_BOFF) != 0U) ? 1U : 0U;
    for (i = 0U; i < 3U; ++i) {
        uint32_t mailbox = 1UL << i;
        if (!s_mailbox_active[i]) continue;
        if (HAL_CAN_IsTxMessagePending(&hcan1, mailbox) == 0U) {
            if (!s_mailbox_aborting[i] &&
                ((CAN1->TSR & (CAN_TSR_TXOK0 << (i * 8U))) != 0U)) {
                ++s_can_tx_frames;
            } else {
                ++s_can_tx_dropped;
            }
            s_mailbox_active[i] = false;
            s_mailbox_aborting[i] = false;
            /* TSR 完成位为写1清除，必须在复用邮箱前单独确认。 */
            CAN1->TSR = CAN_TSR_RQCP0 << (i * 8U);
        } else if (!s_mailbox_aborting[i] &&
                   ((now - s_mailbox_started[i]) >= BOARD_CAN_TX_TIMEOUT_MS)) {
            /* 不对 TSR 做读改写，避免顺带清掉其他邮箱刚完成的状态。 */
            CAN1->TSR = CAN_TSR_ABRQ0 << (i * 8U);
            s_mailbox_aborting[i] = true;
            ++s_can_tx_timeouts;
        }
    }
    if (s_tx_read != s_tx_write) {
        CAN_TxHeaderTypeDef header = {0};
        uint32_t mailbox;
        can_tx_slot_t *slot = &s_tx[s_tx_read % BOARD_CAN_QUEUE_SIZE];
        if ((now - slot->queued_ms) >= BOARD_CAN_TX_TIMEOUT_MS) {
            ++s_tx_read;
            ++s_can_tx_timeouts;
            ++s_can_tx_dropped;
            return;
        }
        if ((s_can_bus_off != 0U) || (HAL_CAN_GetTxMailboxesFreeLevel(&hcan1) == 0U)) return;
        header.StdId = slot->frame.id;
        header.IDE = CAN_ID_STD;
        header.RTR = CAN_RTR_DATA;
        header.DLC = slot->frame.dlc;
        header.TransmitGlobalTime = DISABLE;
        if (HAL_CAN_AddTxMessage(&hcan1, &header, slot->frame.data, &mailbox) == HAL_OK) {
            for (i = 0U; i < 3U; ++i) {
                if (mailbox == (1UL << i)) {
                    s_mailbox_active[i] = true;
                    s_mailbox_aborting[i] = false;
                    s_mailbox_started[i] = now;
                }
            }
            ++s_tx_read;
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
            ++s_can_rx_dropped;
            continue;
        }
        frame.id = (uint16_t)header.StdId;
        frame.dlc = (uint8_t)header.DLC;
        frame.tick_ms = HAL_GetTick();
        count = s_rx_write - s_rx_read;
        if (count >= BOARD_CAN_QUEUE_SIZE) {
            ++s_can_rx_dropped;
            continue;
        }
        s_rx[s_rx_write % BOARD_CAN_QUEUE_SIZE] = frame;
        __DMB();
        ++s_rx_write;
        ++s_can_rx_frames;
        if ((count + 1U) > s_can_rx_queue_peak) s_can_rx_queue_peak = count + 1U;
    }
}

void HAL_CAN_ErrorCallback(CAN_HandleTypeDef *can)
{
    if (can->Instance == CAN1) {
        s_can_last_error = HAL_CAN_GetError(can);
        if ((s_can_last_error & HAL_CAN_ERROR_RX_FOV0) != 0U) ++s_can_rx_dropped;
        ++s_can_errors;
        can->ErrorCode = HAL_CAN_ERROR_NONE;
    }
}
