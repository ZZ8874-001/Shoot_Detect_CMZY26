#include "driver_logic.h"
#include <stddef.h>

bool DriverLogic_ClockCompose(uint16_t low_before, uint16_t high,
                             uint16_t low_after, uint32_t *raw)
{
    /* 进位跨外设同步需要若干内核周期；避开边界一整拍，不忙等。 */
    if ((raw == NULL) || (low_before != low_after) ||
        (low_after == 0U) || (low_after == UINT16_MAX)) {
        return false;
    }
    *raw = ((uint32_t)high << DRIVER_CLOCK_HIGH_SHIFT) | (uint32_t)low_after;
    return true;
}

bool DriverLogic_Advance(driver_cursor_t *cursor, uint32_t head,
                         uint64_t triggers, uint32_t ring_size)
{
    uint32_t delta;
    uint64_t next;
    if ((cursor == NULL) || (ring_size == 0U) ||
        (head >= ring_size) || (cursor->head >= ring_size)) {
        return false;
    }
    delta = (head + ring_size - cursor->head) % ring_size;
    next = cursor->written + delta;
    /* 一个触发只提交一组平均值，允许最多一组转换/DMA 仍在途。 */
    if ((next < cursor->written) || (next > triggers) ||
        ((triggers - next) > 1U)) {
        return false;
    }
    cursor->written = next;
    cursor->head = head;
    return true;
}

bool DriverLogic_Window(uint64_t written, uint64_t valid_begin,
                        uint64_t first, uint32_t count, uint32_t ring_size,
                        uint32_t guard, driver_spans_t *spans)
{
    uint32_t offset;
    uint32_t tail;
    if ((spans == NULL) || (count == 0U) || (guard >= ring_size) ||
        (count > (ring_size - guard)) || (first < valid_begin) ||
        (first > written) || ((uint64_t)count > (written - first)) ||
        ((written - first) > (uint64_t)(ring_size - guard))) {
        return false;
    }
    offset = (uint32_t)(first % ring_size);
    tail = ring_size - offset;
    spans->offset[0] = offset;
    spans->length[0] = (count < tail) ? count : tail;
    spans->offset[1] = 0U;
    spans->length[1] = count - spans->length[0];
    return true;
}

driver_queue_result_t DriverLogic_QueuePush(driver_pulse_queue_t *queue,
    uint64_t now, uint64_t rise, uint32_t width, uint32_t lead,
    uint32_t horizon, uint64_t active_fall, uint32_t generation)
{
    uint8_t position;
    uint8_t i;
    if ((rise < now) || ((rise - now) < lead)) {
        return DRIVER_QUEUE_LATE;
    }
    if (((rise - now) > horizon) || (rise > UINT64_MAX - width)) {
        return DRIVER_QUEUE_FAR;
    }
    if ((active_fall != 0U) &&
        ((rise <= active_fall) || ((rise - active_fall) < lead))) {
        return DRIVER_QUEUE_CONFLICT;
    }
    if (queue->count >= DRIVER_PULSE_QUEUE_DEPTH) {
        return DRIVER_QUEUE_FULL;
    }
    position = queue->count;
    for (i = 0U; i < queue->count; ++i) {
        uint64_t existing = queue->ticks[i];
        uint64_t distance = (rise > existing) ? rise - existing : existing - rise;
        if (distance < ((uint64_t)width + lead)) {
            return DRIVER_QUEUE_CONFLICT;
        }
        if ((position == queue->count) && (rise < existing)) {
            position = i;
        }
    }
    for (i = queue->count; i > position; --i) {
        queue->ticks[i] = queue->ticks[i - 1U];
        queue->generation[i] = queue->generation[i - 1U];
    }
    queue->ticks[position] = rise;
    queue->generation[position] = generation;
    ++queue->count;
    return DRIVER_QUEUE_OK;
}

bool DriverLogic_QueuePop(driver_pulse_queue_t *queue, uint64_t *rise, uint32_t *generation)
{
    uint8_t i;
    if ((queue == NULL) || (rise == NULL) || (queue->count == 0U)) {
        return false;
    }
    *rise = queue->ticks[0];
    if (generation != NULL) *generation = queue->generation[0];
    --queue->count;
    for (i = 0U; i < queue->count; ++i) {
        queue->ticks[i] = queue->ticks[i + 1U];
        queue->generation[i] = queue->generation[i + 1U];
    }
    return true;
}

uint32_t DriverLogic_Isqrt(uint32_t value)
{
    uint32_t result = 0U;
    uint32_t bit = 1UL << DRIVER_ISQRT_TOP_BIT;
    while (bit != 0U) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1) + bit;
        } else {
            result >>= 1;
        }
        bit >>= 2;
    }
    return result;
}
