#include "shot_timing.h"
#include <limits.h>
#include <string.h>

#define SHOT_Q8_MAX 0xFFFFFFFFFFFFULL
#define SHOT_NS_PER_Q8 39.0625

static uint64_t ReadBE(const uint8_t *data, uint32_t length)
{
    uint64_t value = 0U;
    uint32_t i;
    for (i = 0U; i < length; ++i) value = (value << SHOT_WIRE_BYTE_BITS) | data[i];
    return value;
}
static void WriteBE(uint8_t *data, uint64_t value, uint32_t length)
{
    while (length != 0U) { data[--length] = (uint8_t)value; value >>= SHOT_WIRE_BYTE_BITS; }
}
static bool EventValid(const shot_event_t *event)
{
    uint32_t i;
    if ((event->epoch == 0U) || ((event->flags & ~SHOT_WIRE_FLAGS_MASK) != 0U)) return false;
    for (i = 0U; i < SHOT_TIME_FIELDS; ++i) if (event->time_q8[i] > SHOT_Q8_MAX) return false;
    if ((event->flags & (SHOT_CENTER_VALID | SHOT_EXIT_VALID)) ==
        (SHOT_CENTER_VALID | SHOT_EXIT_VALID) && event->time_q8[1] < event->time_q8[0]) return false;
    for (i = 0U; i < SHOT_CHANNELS; ++i) {
        if ((event->flags & (SHOT_CENTER_OUTPUT << i)) != 0U &&
            (((event->flags & (SHOT_CENTER_VALID << i)) == 0U) ||
             event->time_q8[i + SHOT_OUTPUT_TIME_BASE] < event->time_q8[i] ||
             event->time_q8[i + SHOT_OUTPUT_TIME_BASE] - event->time_q8[i] > SHOT_MAX_OUTPUT_LEAD_Q8)) return false;
    }
    return true;
}
bool ShotWire_Encode(const shot_event_t *event, uint32_t part, shot_wire_frame_t *frame)
{
    if (event == NULL || frame == NULL || part >= SHOT_FRAME_COUNT || !EventValid(event)) return false;
    frame->id = (uint16_t)(SHOT_FRAME_BASE + part);
    WriteBE(frame->data + SHOT_WIRE_SEQUENCE_OFFSET, event->sequence, SHOT_WIRE_SEQUENCE_BYTES);
    if (part == 0U) {
        WriteBE(frame->data + SHOT_WIRE_EPOCH_OFFSET, event->epoch, SHOT_WIRE_EPOCH_BYTES);
        frame->data[SHOT_WIRE_VERSION_OFFSET] = (uint8_t)SHOT_WIRE_VERSION;
        frame->data[SHOT_WIRE_FLAGS_OFFSET] = (uint8_t)event->flags;
    } else WriteBE(frame->data + SHOT_WIRE_PAYLOAD_OFFSET, event->time_q8[part - 1U], SHOT_WIRE_TIME_BYTES);
    return true;
}
bool ShotWire_Decode(shot_decoder_t *decoder, uint16_t id, uint8_t dlc,
                     const uint8_t data[SHOT_WIRE_DLC], uint64_t now_ns, shot_event_t *event)
{
    uint32_t part;
    uint16_t sequence;
    uint64_t value;
    if (decoder == NULL || data == NULL || event == NULL) return false;
    if (id < SHOT_FRAME_BASE || id >= SHOT_FRAME_BASE + SHOT_FRAME_COUNT) return false;
    if (dlc != SHOT_WIRE_DLC) { ++decoder->rejected; return false; }
    if (decoder->mask != 0U && now_ns - decoder->started_ns > SHOT_RX_TIMEOUT_NS) {
        ++decoder->incomplete;
        decoder->mask = 0U;
    }
    part = id - SHOT_FRAME_BASE;
    sequence = (uint16_t)ReadBE(data + SHOT_WIRE_SEQUENCE_OFFSET, SHOT_WIRE_SEQUENCE_BYTES);
    if (part == 0U) {
        if (decoder->mask != 0U) ++decoder->incomplete;
        decoder->mask = 0U;
        if (data[SHOT_WIRE_VERSION_OFFSET] != SHOT_WIRE_VERSION ||
            (data[SHOT_WIRE_FLAGS_OFFSET] & ~SHOT_WIRE_FLAGS_MASK) != 0U ||
            ReadBE(data + SHOT_WIRE_EPOCH_OFFSET, SHOT_WIRE_EPOCH_BYTES) == 0U) {
            ++decoder->rejected;
            return false;
        }
        memset(&decoder->event, 0, sizeof(decoder->event));
        decoder->event.epoch = (uint32_t)ReadBE(data + SHOT_WIRE_EPOCH_OFFSET, SHOT_WIRE_EPOCH_BYTES);
        decoder->event.sequence = sequence;
        decoder->event.flags = data[SHOT_WIRE_FLAGS_OFFSET];
        decoder->started_ns = now_ns;
        decoder->mask = 1U;
        return false;
    }
    if (decoder->mask == 0U || sequence != decoder->event.sequence) {
        ++decoder->rejected;
        return false;
    }
    value = ReadBE(data + SHOT_WIRE_PAYLOAD_OFFSET, SHOT_WIRE_TIME_BYTES);
    if ((decoder->mask & (1U << part)) != 0U && decoder->event.time_q8[part - 1U] != value) {
        decoder->mask = 0U;
        ++decoder->rejected;
        return false;
    }
    decoder->event.time_q8[part - 1U] = value;
    decoder->mask |= (uint8_t)(1U << part);
    if (decoder->mask != (1U << SHOT_FRAME_COUNT) - 1U) return false;
    decoder->mask = 0U;
    if (!EventValid(&decoder->event)) { ++decoder->rejected; return false; }
    *event = decoder->event;
    return true;
}

bool ShotSpeed_Encode(uint16_t sequence, uint32_t epoch, uint16_t speed_mm_s,
                      shot_wire_frame_t *frame)
{
    if (frame == NULL || epoch == 0U) return false;
    if (speed_mm_s != SHOT_SPEED_INVALID &&
        (speed_mm_s < SHOT_SPEED_MIN_MM_S || speed_mm_s > SHOT_SPEED_MAX_MM_S))
        return false;
    frame->id = SHOT_SPEED_FRAME_ID;
    WriteBE(frame->data + SHOT_SPEED_SEQUENCE_OFFSET, sequence, SHOT_WIRE_SEQUENCE_BYTES);
    WriteBE(frame->data + SHOT_SPEED_EPOCH_OFFSET, epoch, SHOT_WIRE_EPOCH_BYTES);
    WriteBE(frame->data + SHOT_SPEED_VALUE_OFFSET, speed_mm_s, 2U);
    return true;
}
bool ShotSpeed_Decode(uint16_t id, uint8_t dlc, const uint8_t data[SHOT_SPEED_DLC],
                      uint16_t *sequence, uint32_t *epoch, uint16_t *speed_mm_s)
{
    if (data == NULL || sequence == NULL || epoch == NULL || speed_mm_s == NULL ||
        id != SHOT_SPEED_FRAME_ID || dlc != SHOT_SPEED_DLC)
        return false;
    uint32_t ep = (uint32_t)ReadBE(data + SHOT_SPEED_EPOCH_OFFSET, SHOT_WIRE_EPOCH_BYTES);
    uint16_t speed = (uint16_t)ReadBE(data + SHOT_SPEED_VALUE_OFFSET, 2U);
    if (ep == 0U) return false;
    if (speed != SHOT_SPEED_INVALID &&
        (speed < SHOT_SPEED_MIN_MM_S || speed > SHOT_SPEED_MAX_MM_S))
        return false;
    *sequence = (uint16_t)ReadBE(data + SHOT_SPEED_SEQUENCE_OFFSET, SHOT_WIRE_SEQUENCE_BYTES);
    *epoch = ep;
    *speed_mm_s = speed;
    return true;
}

static bool Project(const shot_clock_map_t *map, uint64_t detector, uint64_t *host)
{
    double delta;
    int64_t difference;
    if (detector > SHOT_Q8_MAX) return false;
    difference = (int64_t)detector - (int64_t)map->detector_anchor_q8;
    delta = (double)difference * map->ns_per_q8;
    if (delta < -(double)map->host_anchor_ns || delta > (double)INT64_MAX) return false;
    if (delta < 0.0) *host = map->host_anchor_ns - (uint64_t)(-delta + 0.5);
    else *host = map->host_anchor_ns + (uint64_t)(delta + 0.5);
    return true;
}
bool ShotClock_AddAnchor(shot_clock_map_t *map, uint32_t epoch,
                         uint64_t detector_q8, uint64_t host_ns, uint64_t tolerance_ns)
{
    uint64_t dq, dh, predicted, residual;
    double ratio;
    if (map == NULL || epoch == 0U || detector_q8 > SHOT_Q8_MAX || tolerance_ns == 0U) return false;
    if (!map->initialized || map->epoch != epoch ||
        (host_ns > map->updated_ns && host_ns - map->updated_ns > SHOT_SYNC_MAX_AGE_NS)) {
        memset(map, 0, sizeof(*map));
        map->initialized = true;
        map->epoch = epoch;
        map->detector_anchor_q8 = detector_q8;
        map->host_anchor_ns = map->updated_ns = host_ns;
        map->ns_per_q8 = SHOT_NS_PER_Q8;
        map->samples = 1U;
        return true;
    }
    if (detector_q8 <= map->detector_anchor_q8 || host_ns <= map->host_anchor_ns) return false;
    dq = detector_q8 - map->detector_anchor_q8;
    dh = host_ns - map->host_anchor_ns;
    /* Separate anchors sufficiently to estimate rate; no instantaneous phase reset. */
    if (dh < SHOT_ANCHOR_MIN_SPACING_NS || dh > SHOT_SYNC_MAX_AGE_NS) return false;
    ratio = (double)dh / (double)dq;
    if (ratio < SHOT_NS_PER_Q8 * SHOT_RATE_MIN_SCALE || ratio > SHOT_NS_PER_Q8 * SHOT_RATE_MAX_SCALE) return false;
    if (!Project(map, detector_q8, &predicted)) return false;
    map->last_residual_ns = (int64_t)host_ns - (int64_t)predicted;
    residual = (uint64_t)(map->last_residual_ns < 0 ? -map->last_residual_ns : map->last_residual_ns);
    if (map->samples >= SHOT_RESIDUAL_MIN_SAMPLES && residual > tolerance_ns) {
        map->locked = false;
        return false;
    }
    if (residual > map->residual_peak_ns && map->samples >= SHOT_RESIDUAL_MIN_SAMPLES)
        map->residual_peak_ns = residual;
    map->ns_per_q8 = ratio;
    /* Fixed first anchor avoids fitting only the immediately preceding noisy pair. */
    map->updated_ns = host_ns;
    ++map->samples;
    map->locked = map->samples >= SHOT_LOCK_ANCHORS;
    if (dh >= SHOT_ANCHOR_REBASE_NS) {
        map->detector_anchor_q8 = detector_q8;
        map->host_anchor_ns = host_ns;
    }
    return true;
}
bool ShotClock_Map(const shot_clock_map_t *map, uint32_t epoch, uint64_t detector_q8,
                    uint64_t now_ns, uint64_t *host_ns)
{
    if (map == NULL || host_ns == NULL || !map->locked || map->epoch != epoch ||
        now_ns < map->updated_ns || now_ns - map->updated_ns > SHOT_SYNC_MAX_AGE_NS) return false;
    return Project(map, detector_q8, host_ns);
}

void ShotRecorder_Init(shot_recorder_t *recorder) { memset(recorder, 0, sizeof(*recorder)); }
bool ShotRecorder_Request(shot_recorder_t *recorder, uint32_t request_id, uint64_t host_ns)
{
    if (request_id == 0U) return false;
    if (recorder->request_pending) { ++recorder->overlapping_requests; return false; }
    recorder->request_id = request_id;
    recorder->request_ns = host_ns;
    recorder->request_pending = true;
    return true;
}
void ShotRecorder_CancelRequest(shot_recorder_t *recorder)
{
    if (recorder->request_pending) ++recorder->cancelled_requests;
    recorder->request_pending = false;
}
void ShotRecorder_Edge(shot_recorder_t *recorder, uint32_t channel, uint64_t host_ns)
{
    shot_edge_t *edge;
    if (channel >= SHOT_CHANNELS) return;
    edge = &recorder->edges[channel][recorder->edge_write[channel]++ % SHOT_EDGE_DEPTH];
    if (edge->time_ns != 0U && !edge->used) ++recorder->edge_overruns;
    edge->time_ns = host_ns;
    edge->used = false;
}
bool ShotRecorder_Event(shot_recorder_t *recorder, const shot_event_t *event, uint64_t received_ns)
{
    shot_record_t *record;
    if (!EventValid(event)) return false;
    if (!recorder->have_event && event->sequence != SHOT_FIRST_SEQUENCE) {
        recorder->sequence_gaps +=
            event->sequence != 0U ? event->sequence - SHOT_FIRST_SEQUENCE : SHOT_FIRST_SEQUENCE;
        ShotRecorder_CancelRequest(recorder);
    }
    if (recorder->have_event && event->epoch == recorder->last_epoch) {
        uint16_t advance = (uint16_t)(event->sequence - recorder->last_sequence);
        if (advance == 0U || advance >= SHOT_SEQUENCE_HALF_RANGE) { ++recorder->duplicates; return false; }
        recorder->sequence_gaps += advance - 1U;
        if (advance > 1U) ShotRecorder_CancelRequest(recorder);
    } else if (recorder->have_event) {
        ++recorder->epoch_changes;
        memset(&recorder->clock, 0, sizeof(recorder->clock));
        memset(recorder->edges, 0, sizeof(recorder->edges));
        ShotRecorder_CancelRequest(recorder);
    }
    recorder->have_event = true;
    recorder->last_epoch = event->epoch;
    recorder->last_sequence = event->sequence;
    if (recorder->written >= SHOT_HISTORY_SIZE) ++recorder->overwritten;
    record = &recorder->records[recorder->written++ % SHOT_HISTORY_SIZE];
    memset(record, 0, sizeof(*record));
    record->archive_number = recorder->written;
    record->event = *event;
    record->received_ns = received_ns;
    return true;
}
static void Resolve(shot_recorder_t *recorder, shot_record_t *record,
                    uint64_t now_ns, uint64_t tolerance_ns)
{
    uint32_t channel;
    uint64_t mapped;
    if ((record->status & SHOT_LOG_CROSSCHECK_OK) != 0U) return;
    if (!ShotClock_Map(&recorder->clock, record->event.epoch, record->event.time_q8[0], now_ns, &mapped)) {
        record->status |= SHOT_LOG_UNSYNCED;
        return;
    }
    record->status &= ~SHOT_LOG_UNSYNCED;
    if ((record->event.flags & SHOT_CENTER_VALID) != 0U) {
        record->center_host_ns = mapped;
        record->status |= SHOT_LOG_MAPPED;
    }
    for (channel = 0U; channel < SHOT_CHANNELS; ++channel) {
        uint32_t i, matches = 0U, found = 0U;
        if ((record->event.flags & (SHOT_CENTER_OUTPUT << channel)) == 0U || record->gpio_ns[channel] != 0U) continue;
        if (!ShotClock_Map(&recorder->clock, record->event.epoch,
                           record->event.time_q8[channel + SHOT_OUTPUT_TIME_BASE], now_ns, &mapped)) continue;
        for (i = 0U; i < SHOT_EDGE_DEPTH; ++i) {
            const shot_edge_t *edge = &recorder->edges[channel][i];
            uint64_t distance = edge->time_ns > mapped ? edge->time_ns - mapped : mapped - edge->time_ns;
            if (edge->time_ns != 0U && !edge->used && distance <= tolerance_ns) { ++matches; found = i; }
        }
        if (matches > 1U) { record->status |= SHOT_LOG_AMBIGUOUS; continue; }
        if (matches == 1U && (record->status & SHOT_LOG_AMBIGUOUS) == 0U) {
            shot_edge_t *edge = &recorder->edges[channel][found];
            edge->used = true;
            record->gpio_ns[channel] = edge->time_ns;
            record->gpio_residual_ns[channel] = (int64_t)edge->time_ns - (int64_t)mapped;
            record->status |= SHOT_LOG_CENTER_GPIO << channel;
        }
    }
    if ((record->status & (SHOT_LOG_CENTER_GPIO | SHOT_LOG_EXIT_GPIO)) ==
        (SHOT_LOG_CENTER_GPIO | SHOT_LOG_EXIT_GPIO) && (record->status & SHOT_LOG_AMBIGUOUS) == 0U)
        record->status |= SHOT_LOG_CROSSCHECK_OK;
    if ((record->event.flags & SHOT_CALIBRATION) != 0U) return;
    if (recorder->request_pending && (record->status & SHOT_LOG_MAPPED) != 0U &&
        record->center_host_ns >= recorder->request_ns &&
        record->center_host_ns - recorder->request_ns <= SHOT_REQUEST_TIMEOUT_NS) {
        uint32_t i;
        uint64_t expected_edge;
        if ((record->event.flags & SHOT_CENTER_OUTPUT) != 0U &&
            ShotClock_Map(&recorder->clock, record->event.epoch,
                          record->event.time_q8[SHOT_OUTPUT_TIME_BASE], now_ns, &expected_edge)) {
            for (i = 0U; i < SHOT_EDGE_DEPTH; ++i) {
                const shot_edge_t *edge = &recorder->edges[0][i];
                if (!edge->used && edge->time_ns >= recorder->request_ns &&
                    edge->time_ns < expected_edge && expected_edge - edge->time_ns > tolerance_ns) {
                    /* An earlier center edge could be a lost first event. Do
                       not silently substitute the following bullet. */
                    record->status |= SHOT_LOG_AMBIGUOUS;
                    ShotRecorder_CancelRequest(recorder);
                    return;
                }
            }
        }
        record->request_id = recorder->request_id;
        record->request_ns = recorder->request_ns;
        record->status |= SHOT_LOG_FIRST;
        recorder->request_pending = false;
        recorder->last_first_record = record->archive_number;
    }
    if ((record->status & SHOT_LOG_FIRST) != 0U) {
        uint32_t i;
        record->first_delay_ns = (int64_t)record->center_host_ns - (int64_t)record->request_ns;
        /* CAN can arrive before an earlier delayed pulse. Recheck at final
           qualification, even though the request was already claimed. */
        if (record->gpio_ns[0] != 0U) {
            for (i = 0U; i < SHOT_EDGE_DEPTH; ++i) {
                const shot_edge_t *edge = &recorder->edges[0][i];
                if (!edge->used && edge->time_ns >= record->request_ns &&
                    edge->time_ns < record->gpio_ns[0] &&
                    record->gpio_ns[0] - edge->time_ns > tolerance_ns) {
                    record->status |= SHOT_LOG_AMBIGUOUS;
                    record->status &= ~(SHOT_LOG_DELAY_VALID | SHOT_LOG_CROSSCHECK_OK);
                    return;
                }
            }
        }
        /* A measured delay is only valid after both independent GPIO comparisons passed. */
        if ((record->status & SHOT_LOG_CROSSCHECK_OK) != 0U) record->status |= SHOT_LOG_DELAY_VALID;
    }
}
void ShotRecorder_Service(shot_recorder_t *recorder, uint64_t now_ns, uint64_t tolerance_ns)
{
    uint64_t start = recorder->written > SHOT_HISTORY_SIZE ? recorder->written - SHOT_HISTORY_SIZE : 0U;
    uint64_t i;
    /* Records are visited in event order; later events cannot steal the first-shot request. */
    for (i = start; i < recorder->written; ++i) {
        shot_record_t *record = &recorder->records[i % SHOT_HISTORY_SIZE];
        if (now_ns >= record->received_ns && now_ns - record->received_ns <= SHOT_RX_TIMEOUT_NS)
            Resolve(recorder, record, now_ns, tolerance_ns);
        else if (recorder->request_pending && record->received_ns >= recorder->request_ns &&
                 (record->event.flags & SHOT_CALIBRATION) == 0U &&
                 (record->status & SHOT_LOG_FIRST) == 0U)
            ShotRecorder_CancelRequest(recorder);
    }
    if (recorder->request_pending && now_ns >= recorder->request_ns &&
        now_ns - recorder->request_ns > SHOT_REQUEST_TIMEOUT_NS + SHOT_RX_TIMEOUT_NS) {
        recorder->request_pending = false;
        ++recorder->request_timeouts;
    }
}
bool ShotRecorder_Read(const shot_recorder_t *recorder, uint64_t number, shot_record_t *record)
{
    if (number == 0U || number > recorder->written || recorder->written - number >= SHOT_HISTORY_SIZE) return false;
    *record = recorder->records[(number - 1U) % SHOT_HISTORY_SIZE];
    return true;
}
