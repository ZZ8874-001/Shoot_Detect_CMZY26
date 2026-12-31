#include "shot_timing.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint64_t Q(uint64_t ns) { return ns * 16U / 625U; }
static shot_event_t Event(uint16_t sequence, uint64_t center_ns)
{
    shot_event_t event = {0};
    event.epoch = 0x12345678U;
    event.sequence = sequence;
    event.flags = 15U;
    event.time_q8[0] = Q(center_ns);
    event.time_q8[1] = Q(center_ns + 1000000U);
    event.time_q8[2] = Q(center_ns + 20000000U);
    event.time_q8[3] = Q(center_ns + 21000000U);
    return event;
}
static void Lock(shot_clock_map_t *map)
{
    uint32_t i;
    for (i = 0U; i < 4U; ++i)
        assert(ShotClock_AddAnchor(map, 0x12345678U, Q(100000000ULL + i * 100000000ULL),
                                   1100000000ULL + i * 100000000ULL, 20000U));
    assert(map->locked);
}
static void Wire(void)
{
    shot_event_t input = Event(65535U, 5000000000ULL), output;
    shot_wire_frame_t frames[5];
    shot_decoder_t decoder = {0};
    uint32_t i;
    const uint8_t bad[8] = {0};
    for (i = 0U; i < 5U; ++i) assert(ShotWire_Encode(&input, i, &frames[i]));
    assert(frames[0].data[0] == 0xFFU && frames[0].data[2] == 0x12U && frames[0].data[6] == 2U);
    assert(!ShotWire_Decode(&decoder, frames[1].id, 8U, frames[1].data, 0U, &output));
    assert(!ShotWire_Decode(&decoder, frames[0].id, 7U, frames[0].data, 0U, &output));
    assert(!ShotWire_Decode(&decoder, SHOT_FRAME_BASE, 8U, bad, 0U, &output));
    /* Out-of-order payload fragments are safe after the header. */
    assert(!ShotWire_Decode(&decoder, frames[0].id, 8U, frames[0].data, 1U, &output));
    for (i = 4U; i > 0U; --i)
        assert(ShotWire_Decode(&decoder, frames[i].id, 8U, frames[i].data, 2U, &output) == (i == 1U));
    assert(output.epoch == input.epoch && output.sequence == input.sequence);
    assert(memcmp(output.time_q8, input.time_q8, sizeof(input.time_q8)) == 0);
    assert(!ShotWire_Decode(&decoder, frames[0].id, 8U, frames[0].data, 5U, &output));
    assert(!ShotWire_Decode(&decoder, frames[1].id, 8U, frames[1].data, SHOT_RX_TIMEOUT_NS + 6U, &output));
    assert(decoder.incomplete == 1U);
    input.time_q8[2] = input.time_q8[0] - 1U;
    assert(!ShotWire_Encode(&input, 0U, &frames[0]));
    puts("PASS shot wire: endian, complete reassembly, wrong length/version, timeout, invalid schedule");
}
static void Clock(void)
{
    shot_clock_map_t map = {0};
    uint64_t host;
    uint32_t i;
    Lock(&map);
    assert(ShotClock_Map(&map, 0x12345678U, Q(450000000ULL), 1450000000ULL, &host));
    assert(host == 1450000000ULL);
    assert(!ShotClock_Map(&map, 9U, Q(450000000ULL), 1450000000ULL, &host));
    assert(!ShotClock_Map(&map, map.epoch, Q(450000000ULL), 4000000000ULL, &host));
    for (i = 5U; i < 100U; ++i)
        assert(ShotClock_AddAnchor(&map, map.epoch, Q(i * 100000000ULL),
                                   1000000000ULL + i * 100000000ULL, 20000U));
    assert(map.locked);
    assert(!ShotClock_AddAnchor(&map, map.epoch, Q(10000000000ULL), 11000100000ULL, 20000U));
    assert(!map.locked);
    assert(ShotClock_AddAnchor(&map, 9U, Q(10U), 12000000000ULL, 20000U));
    assert(!map.locked && map.samples == 1U);
    puts("PASS shot clock: independent anchors, long uptime rebasing, stale maps, wrong epoch, jitter rejection");
}
static void Recorder(void)
{
    static shot_recorder_t recorder;
    shot_event_t event;
    shot_record_t result;
    uint32_t i;
    ShotRecorder_Init(&recorder);
    Lock(&recorder.clock);
    /* Continue an established epoch immediately before sequence rollover. */
    recorder.have_event = true;
    recorder.last_epoch = 0x12345678U;
    recorder.last_sequence = 65534U;
    assert(ShotRecorder_Request(&recorder, 1U, 1450000000ULL));
    assert(!ShotRecorder_Request(&recorder, 2U, 1450000001ULL));
    event = Event(65535U, 500000000ULL);
    ShotRecorder_Edge(&recorder, 0U, 1520001000ULL);
    ShotRecorder_Edge(&recorder, 1U, 1520999000ULL);
    assert(ShotRecorder_Event(&recorder, &event, 1530000000ULL));
    ShotRecorder_Service(&recorder, 1530000000ULL, 20000U);
    assert(ShotRecorder_Read(&recorder, 1U, &result));
    assert((result.status & SHOT_LOG_DELAY_VALID) != 0U);
    assert(result.first_delay_ns == 50000000LL && result.request_id == 1U);
    assert(!ShotRecorder_Event(&recorder, &event, 1530000001ULL));
    event = Event(0U, 550000000ULL);
    assert(ShotRecorder_Event(&recorder, &event, 1580000000ULL));
    ShotRecorder_Service(&recorder, 1580000000ULL, 20000U);
    assert(ShotRecorder_Read(&recorder, 2U, &result));
    assert((result.status & SHOT_LOG_FIRST) == 0U);
    assert(recorder.sequence_gaps == 0U);
    for (i = 1U; i < SHOT_HISTORY_SIZE + 1U; ++i) {
        event = Event((uint16_t)i, 550000000ULL + i * 20000000ULL);
        assert(ShotRecorder_Event(&recorder, &event, 2000000000ULL + i));
    }
    assert(recorder.overwritten == 2U && !ShotRecorder_Read(&recorder, 1U, &result));
    puts("PASS shot archive: first only, held-request overlap, wire duplicates, sequence wrap, ring overwrite");
}
static void FailClosed(void)
{
    static shot_recorder_t recorder;
    shot_event_t event = Event(1U, 500000000ULL);
    shot_record_t result;
    ShotRecorder_Init(&recorder);
    assert(ShotRecorder_Event(&recorder, &event, 1530000000ULL));
    ShotRecorder_Service(&recorder, 1530000000ULL, 20000U);
    assert(ShotRecorder_Read(&recorder, 1U, &result));
    assert((result.status & SHOT_LOG_UNSYNCED) != 0U && (result.status & SHOT_LOG_DELAY_VALID) == 0U);
    Lock(&recorder.clock);
    assert(ShotRecorder_Request(&recorder, 1U, 1540000000ULL));
    event = Event(2U, 550000000ULL);
    ShotRecorder_Edge(&recorder, 0U, 1570000000ULL);
    ShotRecorder_Edge(&recorder, 0U, 1570001000ULL);
    ShotRecorder_Edge(&recorder, 1U, 1571000000ULL);
    assert(ShotRecorder_Event(&recorder, &event, 1580000000ULL));
    ShotRecorder_Service(&recorder, 1580000000ULL, 20000U);
    assert(ShotRecorder_Read(&recorder, 2U, &result));
    assert((result.status & SHOT_LOG_AMBIGUOUS) != 0U && (result.status & SHOT_LOG_DELAY_VALID) == 0U);
    assert(ShotRecorder_Request(&recorder, 2U, 1590000000ULL));
    event = Event(4U, 600000000ULL);
    assert(ShotRecorder_Event(&recorder, &event, 1630000000ULL));
    assert(!recorder.request_pending && recorder.sequence_gaps == 1U);
    assert(ShotRecorder_Request(&recorder, 3U, 1640000000ULL));
    ShotRecorder_Service(&recorder, 3000000000ULL, 20000U);
    assert(recorder.request_timeouts == 1U);
    assert(ShotRecorder_Request(&recorder, 4U, 3100000000ULL));
    event = Event(5U, 700000000ULL); event.epoch = 8U;
    assert(ShotRecorder_Event(&recorder, &event, 3200000000ULL));
    assert(!recorder.request_pending && !recorder.clock.initialized);
    puts("PASS shot failures: no sync, ambiguous GPIO, missing first packet, timeout, segment change");
}
static void EarlierPulseAfterCan(void)
{
    static shot_recorder_t recorder;
    shot_event_t event = Event(2U, 550000000ULL);
    shot_record_t result;
    ShotRecorder_Init(&recorder);
    Lock(&recorder.clock);
    /* Existing sequence baseline, so the missing first cannot be inferred from
       a sequence gap alone; its delayed edge must still veto the result. */
    recorder.have_event = true;
    recorder.last_epoch = event.epoch;
    recorder.last_sequence = 1U;
    assert(ShotRecorder_Request(&recorder, 1U, 1500000000ULL));
    assert(ShotRecorder_Event(&recorder, &event, 1551000000ULL));
    ShotRecorder_Service(&recorder, 1551000000ULL, 20000U);
    /* Lost first CAN record: its delayed GPIO arrives after the second CAN record. */
    ShotRecorder_Edge(&recorder, 0U, 1560000000ULL);
    ShotRecorder_Edge(&recorder, 0U, 1570000000ULL);
    ShotRecorder_Edge(&recorder, 1U, 1571000000ULL);
    ShotRecorder_Service(&recorder, 1580000000ULL, 20000U);
    assert(ShotRecorder_Read(&recorder, 1U, &result));
    assert((result.status & SHOT_LOG_AMBIGUOUS) != 0U && (result.status & SHOT_LOG_DELAY_VALID) == 0U);
    puts("PASS first-shot ordering: an earlier delayed pulse cannot turn the second bullet into a valid first result");
}
int main(void) { Wire(); Clock(); Recorder(); FailClosed(); EarlierPulseAfterCan(); return 0; }
