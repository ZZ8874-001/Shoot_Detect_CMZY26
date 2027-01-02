#include "driver_logic.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>

static void TestClock(void)
{
    uint32_t raw = 0U;
    assert(!DriverLogic_ClockCompose(65535U, 0U, 65535U, &raw));
    assert(!DriverLogic_ClockCompose(0U, 1U, 0U, &raw));
    assert(!DriverLogic_ClockCompose(65534U, 1U, 1U, &raw));
    assert(DriverLogic_ClockCompose(1U, 1U, 1U, &raw) && raw == 65537U);
    assert(DriverLogic_ClockCompose(42U, 65535U, 42U, &raw));
    assert(raw == 0xFFFF002AUL);
    assert((uint32_t)(0x00000002UL - 0xFFFFFFFEUL) == 4U);
}

static void TestCursor(void)
{
    driver_cursor_t cursor = {0};
    uint64_t produced;
    for (produced = 1U; produced < 200000U; ++produced) {
        uint32_t head = (uint32_t)(produced % 8192U);
        assert(DriverLogic_Advance(&cursor, head, produced, 8192U));
        assert(cursor.written == produced);
        assert(DriverLogic_Advance(&cursor, head, produced + 1U, 8192U));
    }
    {
        driver_cursor_t unchanged = cursor;
        assert(!DriverLogic_Advance(&cursor, cursor.head, cursor.written + 8192U, 8192U));
        assert(cursor.written == unchanged.written && cursor.head == unchanged.head);
        assert(!DriverLogic_Advance(&cursor, cursor.head, cursor.written - 1U, 8192U));
        assert(!DriverLogic_Advance(&cursor, 8192U, cursor.written, 8192U));
    }
}

static void TestWindows(void)
{
    driver_spans_t spans;
    uint64_t first;
    for (first = 1U; first < 20000U; first += 17U) {
        uint32_t length;
        for (length = 1U; length <= 2048U; length += 19U) {
            uint32_t i;
            assert(DriverLogic_Window(first + length, 1U, first, length, 8192U, 32U, &spans));
            assert(spans.length[0] + spans.length[1] == length);
            assert(spans.offset[0] + spans.length[0] <= 8192U);
            for (i = 0U; i < length; ++i) {
                uint32_t actual = (i < spans.length[0]) ? spans.offset[0] + i :
                                                    spans.offset[1] + i - spans.length[0];
                assert(actual == (uint32_t)((first + i) % 8192U));
            }
        }
    }
    assert(!DriverLogic_Window(10000U, 1U, 1800U, 64U, 8192U, 32U, &spans));
    assert(DriverLogic_Window(10000U, 1U, 1840U, 64U, 8192U, 32U, &spans));
    assert(!DriverLogic_Window(10U, 1U, 0U, 5U, 8192U, 32U, &spans));
    assert(!DriverLogic_Window(10U, 1U, 9U, 2U, 8192U, 32U, &spans));
    assert(!DriverLogic_Window(10U, 1U, UINT64_MAX - 1U, 4U, 8192U, 32U, &spans));
}

static void TestPulseQueue(void)
{
    driver_pulse_queue_t queue = {0};
    uint64_t out;
    uint32_t generation = 0U;
    uint64_t now = 65530U;
    uint32_t i;
    assert(DriverLogic_QueuePush(&queue, now, now + 2U, 5U, 3U, 5000U, 0U, 7U) == DRIVER_QUEUE_LATE);
    assert(DriverLogic_QueuePush(&queue, now, now + 5001U, 5U, 3U, 5000U, 0U, 7U) == DRIVER_QUEUE_FAR);
    assert(DriverLogic_QueuePush(&queue, now, 65534U, 5U, 3U, 5000U, 0U, 7U) == DRIVER_QUEUE_OK);
    assert(DriverLogic_QueuePush(&queue, now, 65540U, 5U, 3U, 5000U, 0U, 7U) == DRIVER_QUEUE_CONFLICT);
    assert(DriverLogic_QueuePush(&queue, now, 65542U, 5U, 3U, 5000U, 0U, 9U) == DRIVER_QUEUE_OK);
    assert(DriverLogic_QueuePop(&queue, &out, &generation) && out == 65534U && generation == 7U);
    assert(DriverLogic_QueuePop(&queue, &out, &generation) && out == 65542U && generation == 9U);
    assert(!DriverLogic_QueuePop(&queue, &out, &generation));
    assert(DriverLogic_QueuePush(&queue, now, now + 10U, 5U, 3U, 5000U, now + 8U, 7U) == DRIVER_QUEUE_CONFLICT);
    for (i = 8U; i > 0U; --i)
        assert(DriverLogic_QueuePush(&queue, now, now + i * 10U, 5U, 3U, 5000U, 0U, 7U) == DRIVER_QUEUE_OK);
    assert(DriverLogic_QueuePush(&queue, now, now + 100U, 5U, 3U, 5000U, 0U, 7U) == DRIVER_QUEUE_FULL);
    for (i = 1U; i <= 8U; ++i)
        assert(DriverLogic_QueuePop(&queue, &out, &generation) && out == now + i * 10U && generation == 7U);
}

static void TestRoot(void)
{
    uint32_t value;
    for (value = 0U; value < 100000U; ++value) {
        uint64_t root = DriverLogic_Isqrt(value);
        assert(root * root <= value && (root + 1U) * (root + 1U) > value);
    }
    assert(DriverLogic_Isqrt(UINT32_MAX) == 65535U);
}

int main(void)
{
    TestClock(); TestCursor(); TestWindows(); TestPulseQueue(); TestRoot();
    puts("PASS: cascade snapshots, DMA laps, window lifetime, pulse scheduling, noise arithmetic");
    return 0;
}
