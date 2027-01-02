#ifndef APP_DRIVER_LOGIC_H
#define APP_DRIVER_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

/* 已完成读取校验的切片摘要；不携带会被DMA覆盖的指针。 */
typedef struct {
    uint64_t first;
    uint64_t sum_sq;
    uint32_t segment;
    uint32_t count;
    uint32_t sum;
    uint32_t minimum;
    uint32_t maximum;
} driver_sample_stats_t;

typedef struct {
    uint64_t written;
    uint32_t head;
} driver_cursor_t;

typedef struct {
    uint32_t offset[2];
    uint32_t length[2];
} driver_spans_t;

#define DRIVER_PULSE_QUEUE_DEPTH 8U
#define DRIVER_CLOCK_HIGH_SHIFT 16U  /* TIM15 高位与 TIM1 低位的拼接位移 */
#define DRIVER_ISQRT_TOP_BIT 30U

typedef struct {
    uint64_t ticks[DRIVER_PULSE_QUEUE_DEPTH]; /* 全局累计 tick，跨段保留 */
    uint32_t generation[DRIVER_PULSE_QUEUE_DEPTH]; /* 预约时采样时钟代次 */
    uint8_t count;
} driver_pulse_queue_t;

typedef enum {
    DRIVER_QUEUE_OK = 0,
    DRIVER_QUEUE_LATE,
    DRIVER_QUEUE_FAR,
    DRIVER_QUEUE_FULL,
    DRIVER_QUEUE_CONFLICT
} driver_queue_result_t;

bool DriverLogic_ClockCompose(uint16_t low_before, uint16_t high,
                             uint16_t low_after, uint32_t *raw);
bool DriverLogic_Advance(driver_cursor_t *cursor, uint32_t head,
                         uint64_t triggers, uint32_t ring_size);
bool DriverLogic_Window(uint64_t written, uint64_t valid_begin,
                        uint64_t first, uint32_t count, uint32_t ring_size,
                        uint32_t guard, driver_spans_t *spans);
driver_queue_result_t DriverLogic_QueuePush(driver_pulse_queue_t *queue,
    uint64_t now, uint64_t rise, uint32_t width, uint32_t lead,
    uint32_t horizon, uint64_t active_fall, uint32_t generation);
bool DriverLogic_QueuePop(driver_pulse_queue_t *queue, uint64_t *rise, uint32_t *generation);
uint32_t DriverLogic_Isqrt(uint32_t value);

#endif
