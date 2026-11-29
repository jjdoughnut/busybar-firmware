/**
 * @file encoder_filter.h
 * Two-stage software filter for noisy/bouncing quadrature rotary encoders.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENCODER_FILTER_DEFAULT_SETTLE_MS              (30U)
#define ENCODER_FILTER_DEFAULT_REVERSAL_LOCKOUT_MS    (200U)
#define ENCODER_FILTER_DEFAULT_REVERSAL_CONFIRM_STEPS (2U)

#define ENCODER_FILTER_MAX_SETTLE_MS              (500U)
#define ENCODER_FILTER_MAX_REVERSAL_LOCKOUT_MS    (2000U)
#define ENCODER_FILTER_MAX_REVERSAL_CONFIRM_STEPS (10U)

typedef struct {
    /** Fixed window (ms) to accumulate raw deltas before deciding step direction.
     *  Set to 0 to evaluate every incoming packet immediately. */
    uint32_t settle_ms;

    /** Cooldown (ms) after an emitted step during which opposite-direction steps
     *  are treated as glitches unless confirmed. Set to 0 to disable. */
    uint32_t reversal_lockout_ms;

    /** Consecutive opposite-direction steps required to flip direction before
     *  reversal_lockout_ms expires. Set to 0 for strict time-only lockout. */
    uint8_t reversal_confirm_steps;
} EncoderFilterConfig;

typedef enum {
    EncoderFilterResultNone,
    EncoderFilterResultEmitUp,
    EncoderFilterResultEmitDown,
    EncoderFilterResultDropCancel,
    EncoderFilterResultDropReverse,
} EncoderFilterResult;

typedef struct {
    EncoderFilterConfig config;
    int32_t pending_delta;
    bool settle_active;
    int8_t last_dir;
    uint32_t last_emit_ms;
    uint8_t reverse_streak;
    uint32_t emitted_count;
    uint32_t dropped_cancel_count;
    uint32_t dropped_reverse_count;
} EncoderFilter;

EncoderFilterConfig encoder_filter_default_config(void);

void encoder_filter_init(EncoderFilter* filter, const EncoderFilterConfig* config);

void encoder_filter_reset_state(EncoderFilter* filter);

void encoder_filter_set_config(EncoderFilter* filter, const EncoderFilterConfig* config);

/**
 * @brief Feed a raw signed encoder delta into the filter.
 *
 * When settle_ms > 0, deltas are accumulated and *start_timer_out is set to true
 * on the first delta of a new settle window; the caller must then invoke
 * encoder_filter_flush() after settle_ms.
 *
 * When settle_ms == 0, the direction-reversal guard is evaluated immediately.
 */
EncoderFilterResult encoder_filter_feed(
    EncoderFilter* filter,
    int16_t delta,
    uint32_t now_ms,
    bool* start_timer_out);

/**
 * @brief Finalize the active settle window and evaluate the direction-reversal guard.
 *
 * Safe to call if no settle window is active (returns EncoderFilterResultNone).
 */
EncoderFilterResult
    encoder_filter_flush(EncoderFilter* filter, uint32_t now_ms, int32_t* net_delta_out);

#ifdef __cplusplus
}
#endif
