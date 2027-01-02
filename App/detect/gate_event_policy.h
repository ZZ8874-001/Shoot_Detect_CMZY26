#ifndef APP_GATE_EVENT_POLICY_H
#define APP_GATE_EVENT_POLICY_H

#include "gate_detector.h"

/* 事件序号与正式帧资格（无HAL纯策略）：
 * CONFIRMED 占号并发正式五帧(+速度帧)；SUSPECT/MERGED 占号但不发正式帧，
 * 后续 CONFIRMED 保留缺口；REJECTED 不占号也不发帧。缺口只表示首发归属
 * 不确定，不能仅凭缺口判定CAN丢帧。 */
static inline bool GateEventPolicy_OccupiesSequence(uint32_t classification)
{
    return (classification == (uint32_t)GATE_CLASS_CONFIRMED) ||
           (classification == (uint32_t)GATE_CLASS_SUSPECT) ||
           (classification == (uint32_t)GATE_CLASS_MERGED);
}

static inline bool GateEventPolicy_EmitsFrame(uint32_t classification)
{
    return classification == (uint32_t)GATE_CLASS_CONFIRMED;
}

static inline uint32_t GateEventPolicy_GapAdvance(uint16_t submitted, uint16_t previous_emitted)
{
    if (previous_emitted == 0U) return (submitted > 1U) ? (uint32_t)(submitted - 1U) : 0U;
    uint16_t advance = (uint16_t)(submitted - previous_emitted);
    if (advance == 0U || advance >= 0x8000U) return 0U;
    return (advance > 1U) ? (uint32_t)(advance - 1U) : 0U;
}

#endif
