/**
 * @file input_encoder_filter.h
 * @brief Two-stage software filter for noisy or bouncing quadrature rotary encoders.
 *
 * Filters raw signed encoder delta packets coming from the input controller:
 * - Stage 1 (settle window): counts incoming packets by sign (+1 / -1) over a fixed
 *   millisecond window so mid-detent contact bounces cancel out while preserving 1:1
 *   step scaling during fast rotation.
 * - Stage 2 (reversal guard): suppresses opposite-direction spikes that occur within
 *   a cooldown window after an emitted step unless enough consecutive opposite steps
 *   confirm an intentional reversal.
 *
 * Instances are not internally synchronized and must be accessed from a single thread.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Default settle window duration in milliseconds. */
#define INPUT_ENCODER_FILTER_DEFAULT_SETTLE_MS (30U)

/** Default reversal lockout cooldown in milliseconds. */
#define INPUT_ENCODER_FILTER_DEFAULT_REVERSAL_LOCKOUT_MS (200U)

/** Default consecutive opposite steps required to override an active reversal lockout. */
#define INPUT_ENCODER_FILTER_DEFAULT_REVERSAL_CONFIRM_STEPS (2U)

/** Maximum allowed settle window duration in milliseconds. */
#define INPUT_ENCODER_FILTER_MAX_SETTLE_MS (500U)

/** Maximum allowed reversal lockout cooldown in milliseconds. */
#define INPUT_ENCODER_FILTER_MAX_REVERSAL_LOCKOUT_MS (2000U)

/** Maximum allowed consecutive confirmation steps for immediate reversal. */
#define INPUT_ENCODER_FILTER_MAX_REVERSAL_CONFIRM_STEPS (10U)

/**
 * @brief Runtime configuration for an InputEncoderFilter instance.
 */
typedef struct {
    uint32_t settle_ms; /**< Fixed window (ms) to accumulate packet signs; 0 evaluates immediately */
    uint32_t
        reversal_lockout_ms; /**< Cooldown (ms) guarding against opposite-direction glitches; 0 disables */
    uint8_t
        reversal_confirm_steps; /**< Opposite steps needed to flip before lockout expires; 0 for strict time lockout */
} InputEncoderFilterConfig;

/**
 * @brief Outcome of feeding or flushing an InputEncoderFilter.
 */
typedef enum {
    InputEncoderFilterResultNone, /**< Buffered in settle window or no active window to flush */
    InputEncoderFilterResultEmitUp, /**< Emit one or more upward (positive) encoder steps */
    InputEncoderFilterResultEmitDown, /**< Emit one or more downward (negative) encoder steps */
    InputEncoderFilterResultDropCancel, /**< Settle window packet signs canceled out to zero */
    InputEncoderFilterResultDropReverse, /**< All opposite-direction steps were suppressed by reversal guard */
    InputEncoderFilterResultMax, /**< Enum upper bound for validation and table sizing */
} InputEncoderFilterResult;

/**
 * @brief Detailed result produced by input_encoder_filter_feed() and input_encoder_filter_flush().
 */
typedef struct {
    InputEncoderFilterResult result; /**< Classification of this filter step */
    uint32_t step_count; /**< Number of steps to emit (non-zero only for EmitUp/EmitDown) */
    int32_t net_steps; /**< Signed net packet count evaluated before direction gating */
    bool should_start_timer; /**< True when the caller must start a one-shot settle timer for settle_ms */
} InputEncoderFilterOutput;

/**
 * @brief State of an InputEncoderFilter instance.
 *
 * Caller owns the storage and must initialize it via input_encoder_filter_init().
 */
typedef struct {
    InputEncoderFilterConfig config; /**< Active filter configuration */
    int32_t pending_steps; /**< Signed packet count accumulated during the current settle window */
    bool is_settle_active; /**< True while a settle window is open awaiting flush */
    int8_t last_dir; /**< Last accepted rotation direction: -1, 0 (none yet), or +1 */
    uint32_t last_emit_ms; /**< Timestamp (ms) of the last emitted step */
    uint8_t reverse_streak; /**< Consecutive opposite steps seen during active reversal lockout */
    uint32_t emitted_count; /**< Total emitted steps since initialization */
    uint32_t dropped_cancel_count; /**< Total settle windows canceled to zero since initialization */
    uint32_t
        dropped_reverse_count; /**< Total opposite steps dropped by reversal guard since initialization */
} InputEncoderFilter;

/**
 * @brief Return the default encoder filter configuration.
 *
 * @returns default InputEncoderFilterConfig value
 */
InputEncoderFilterConfig input_encoder_filter_default_config(void);

/**
 * @brief Initialize an encoder filter instance and zero its runtime state and statistics.
 *
 * @param[out] instance pointer to the filter instance to initialize
 * @param[in] config optional initial configuration, or @c NULL to use defaults
 */
void input_encoder_filter_init(
    InputEncoderFilter* instance,
    const InputEncoderFilterConfig* config);

/**
 * @brief Reset transient window and direction-lock state while preserving configuration and statistics.
 *
 * @param[in,out] instance pointer to the filter instance
 */
void input_encoder_filter_reset_state(InputEncoderFilter* instance);

/**
 * @brief Update filter configuration and reset transient runtime state.
 *
 * @param[in,out] instance pointer to the filter instance
 * @param[in] config pointer to the new configuration (must not be @c NULL)
 */
void input_encoder_filter_set_config(
    InputEncoderFilter* instance,
    const InputEncoderFilterConfig* config);

/**
 * @brief Feed one raw signed encoder delta packet into the filter.
 *
 * Packets are counted by sign (+1 for delta > 0, -1 for delta < 0) to match stock
 * 1-step-per-packet scaling. When settle_ms > 0, the first packet of a window sets
 * output.should_start_timer to true and buffers the count until input_encoder_filter_flush()
 * is called. When settle_ms == 0, the direction-reversal guard is evaluated immediately.
 *
 * @param[in,out] instance pointer to the filter instance
 * @param[in] delta raw signed encoder delta from hardware (0 is ignored)
 * @param[in] now_ms current monotonic timestamp in milliseconds
 * @returns filter decision, step count to emit, and timer start flag
 */
InputEncoderFilterOutput
    input_encoder_filter_feed(InputEncoderFilter* instance, int16_t delta, uint32_t now_ms);

/**
 * @brief Finalize the active settle window and evaluate the direction-reversal guard.
 *
 * Safe to call when no settle window is active (returns InputEncoderFilterResultNone).
 *
 * @param[in,out] instance pointer to the filter instance
 * @param[in] now_ms current monotonic timestamp in milliseconds
 * @returns filter decision and exact number of steps to emit in the winning direction
 */
InputEncoderFilterOutput input_encoder_filter_flush(InputEncoderFilter* instance, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
