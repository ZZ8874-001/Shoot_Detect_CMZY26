#include "shot_host.h"
#include "includes.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

test_dwt_t test_dwt;
uint32_t test_uid = 0x12345678U, test_primask;
CAN_HandleTypeDef hcan2 = {HAL_CAN_STATE_LISTENING};
float shoot_delay;
static uint8_t probe[8];
static uint32_t probe_count;
static uint64_t current_ns;

uint32_t HAL_GetTick(void) { return (uint32_t)(current_ns / 1000000U); }
uint32_t HAL_CAN_GetTxMailboxesFreeLevel(CAN_HandleTypeDef *can) { (void)can; return 3U; }
uint32_t HAL_CAN_AddTxMessage(CAN_HandleTypeDef *can, CAN_TxHeaderTypeDef *header,
                             uint8_t bytes[8], uint32_t *mailbox)
{
    (void)can;
    assert(test_primask == 1U && header->StdId == SHOT_PROBE_ID);
    memcpy(probe, bytes, sizeof(probe));
    ++probe_count;
    *mailbox = 1U;
    return HAL_OK;
}
static void Time(uint64_t ns)
{
    assert(ns >= current_ns);
    /* Simulates the actual 32-bit hardware wrap; service extends it. */
    test_dwt.CYCCNT += (uint32_t)((ns - current_ns) * 168U / 1000U);
    current_ns = ns;
}
static uint64_t Q(uint64_t ns) { return ns * 16U / 625U; }
static uint32_t Epoch(void)
{
    return ((uint32_t)probe[4] << 24U) | ((uint32_t)probe[5] << 16U) |
           ((uint32_t)probe[6] << 8U) | probe[7];
}
static void Receive(const shot_event_t *event)
{
    uint32_t i;
    for (i = 0U; i < SHOT_FRAME_COUNT; ++i) {
        shot_wire_frame_t frame;
        assert(ShotWire_Encode(event, i, &frame));
        ShotHost_CanRxFromISR(frame.id, 8U, frame.data);
    }
}
int main(void)
{
    uint32_t i;
    shot_event_t event = {0};
    shot_record_t first;
    ShotHost_Init();
    assert(shoot_delay < 0.0f && !s_shot_host.captures_enabled);
    ShotHost_EnableCaptures(true);
    for (i = 0U; i < 4U; ++i) {
        uint64_t start = 400000000ULL + i * 100000000ULL;
        Time(start); ShotHost_Service();
        assert(probe_count == i + 1U);
        event.epoch = Epoch();
        event.sequence = ((uint16_t)probe[2] << 8U) | probe[3];
        event.flags = 31U;
        /* Device time is 1 ms behind the host; both physical edges at start+10 ms. */
        event.time_q8[0] = event.time_q8[1] = event.time_q8[2] = event.time_q8[3] = Q(start + 9000000ULL);
        Time(start + 1000000U); Receive(&event); ShotHost_Service();
        Time(start + 10000000U); ShotHost_EdgeFromISR(0U); ShotHost_EdgeFromISR(1U); ShotHost_Service();
    }
    assert(s_shot_host.sync_locked && s_shot_archive.written == 0U);
    Time(750000000U); ShotHost_RequestLevel(true); ShotHost_Service();
    ShotHost_RequestLevel(true); /* Held request must not create a second request. */
    assert(s_shot_host.request_number == 1U);
    event.flags = 15U; event.sequence = 1U;
    event.time_q8[0] = Q(799000000U); event.time_q8[1] = Q(800000000U);
    event.time_q8[2] = Q(819000000U); event.time_q8[3] = Q(820000000U);
    Time(805000000U); Receive(&event); ShotHost_Service();
    assert(!s_shot_host.first_delay_valid);
    Time(820000000U); ShotHost_EdgeFromISR(0U); ShotHost_Service();
    Time(821000000U); ShotHost_EdgeFromISR(1U); ShotHost_Service();
    assert(s_shot_host.first_delay_valid && s_shot_host.first_delay_ns == 50000000ULL);
    assert(shoot_delay > 0.04999f && shoot_delay < 0.05001f);
    assert(ShotRecorder_Read(&s_shot_archive, 1U, &first));
    assert(first.request_id == 1U && first.gpio_ns[0] == 820000000U);
    /* Subsequent bullets are archived without additional latency results. */
    event.sequence = 2U;
    for (i = 0U; i < 4U; ++i) event.time_q8[i] += Q(40000000U);
    Time(845000000U); Receive(&event); ShotHost_Service();
    Time(860000000U); ShotHost_EdgeFromISR(0U); ShotHost_Service();
    Time(861000000U); ShotHost_EdgeFromISR(1U); ShotHost_Service();
    assert(s_shot_archive.written == 2U && s_shot_archive.last_first_record == 1U);
    /* No new calibration while permission is held. */
    assert(probe_count == 4U);
    for (i = 1U; i < 60U; ++i) {
        Time(861000000ULL + i * 1000000000ULL);
        ShotHost_Service();
        assert(ShotHost_NowNs() == current_ns);
    }
    assert(test_primask == 0U);
    puts("PASS actual host service: idle two-wire calibration, request acceptance, CAN-before-GPIO, first-only 50 ms, later archive, 32-bit DWT wrap");
    return 0;
}
