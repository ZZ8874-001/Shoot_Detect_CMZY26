#ifndef APP_SHOT_REPORT_H
#define APP_SHOT_REPORT_H

#include "can_raw.h"
#include "shot_timing.h"

/* Future detector calls Publish only after final sample validation and pulse scheduling.
 * Epoch is a nonzero session/segment token negotiated by the host, never a boot constant.
 * This module does not drive outputs or compute firing latency/speed/frequency. */
board_result_t ShotReport_BeginEpoch(uint32_t epoch);
void ShotReport_SetContext(uint32_t segment, uint32_t configuration);
board_result_t ShotReport_Publish(const shot_event_t *event);
/* Idle calibration uses the two existing output lines, no additional SYNC wire.
   Optical events must be disabled by the caller while a probe is in progress. */
bool ShotReport_OnCan(const can_raw_frame_t *frame);
void ShotReport_Service(void);
bool ShotReport_IsIdle(void);
typedef struct {
    uint32_t epoch, queued, reported, dropped, aborted;
} shot_report_metrics_t;
extern volatile shot_report_metrics_t s_shot_report;

#endif
