#ifndef MOCK_RUNTIME_H
#define MOCK_RUNTIME_H
#include "board.h"
#include "shot_timing.h"

typedef struct {
    uint64_t microseconds;
    uint32_t config_faults, factory_vref, vref_code, reference_code, tia_code, stream_code, follower_code;
    uint32_t illuminated_tia_code, illuminated_stream_code, dac_ready_us;
    uint32_t emitter_low_calls, illuminated_diagnostic_groups;
    uint32_t dma_starts, adc_inits, opamp_starts, dac_starts, dac_code, reset_count;
    uint32_t channel, single_diff, sampling_time, pulse_cancels, observer_count;
    uint32_t timer_access_target, timer_access_count;
    uint32_t clock_hz, init_first_us;
    bool clock_present, software_conversions, calibration_completes, ready_completes;
    bool stop_completes, disable_completes, timer_edge_injected;
    bool differential_calibration_completes;
    bool emitter_pin_low, pulse_pin_low, dac_fails, filter_fails, notify_fails;
    bool opamp_fails;
    bool dma_arming_fails;
    bool hp_waveform, hp_no_response, hp_clipping;
    uint64_t hp_edge_us;
    float hp_amplitude;
    float hp_level, hp_response;
    bool can_release, alternating;
    const uint16_t *waveform;
    uint32_t waveform_len, waveform_pos;
    bool waveform_active;
    uint32_t pulse_pair_calls, pulse_pair_mask;
    uint32_t pulse_pair_busy, pulse_pair_successes, pulse_pair_forced_mask;
    board_result_t pulse_pair_result;
    uint32_t shot_header_count, shot_header_flags, shot_header_epoch;
    uint32_t can_tx_frames; uint16_t can_tx_id; uint8_t can_tx_data[8];
    uint64_t pulse_pair_exit, pulse_pair_center;
    bool pulse_level[BOARD_PULSE_CHANNELS];
    uint32_t pulse_rises[BOARD_PULSE_CHANNELS], pulse_falls[BOARD_PULSE_CHANNELS];
    uint64_t pulse_rise_us[BOARD_PULSE_CHANNELS], pulse_fall_us[BOARD_PULSE_CHANNELS];
    shot_decoder_t shot_decoder;
    shot_event_t shot_event;
    uint32_t shot_events;
    volatile uint16_t *buffer;
    uint32_t written, adc_ready_us;
} mock_runtime_t;
extern mock_runtime_t mock;
void Mock_Init(void);
void Mock_HardwareStep(uint32_t microseconds);
void Mock_DriverStep(uint32_t microseconds);
void Mock_AppStep(uint32_t microseconds);
void Mock_DriverFor(uint32_t microseconds);
void Mock_AppFor(uint32_t microseconds);
void Mock_SetTime(uint64_t microseconds);
void Mock_CanRxInject(uint16_t id, const uint8_t data[8]);
void Mock_CanResetTx(void);
#endif
