/**
 * @file input_encoder_filter.h
 * @brief Burst-collapsing directional heuristic filter for chattering rotary encoders.
 *
 * Designed for rotary encoders whose hardware contact chatter produces large
 * unidirectional negative count spikes while valid detent transitions still
 * emit clean small deltas (+1 / -1):
 * - Positive entry (+1 out of idle) emits InputKeyUp immediately (0 ms lag)
 *   and suppresses subsequent chatter until the wheel is quiet for idle_ms.
 * - Negative entry buffers briefly (50 ms for a clean lone -1, 100 ms for any
 *   multi-packet or noisy burst) so forward clicks that start with chatter but
 *   settle with a +1 exit edge or accumulate >= +2 forward counts still resolve
 *   as InputKeyUp, while mid-burst +1 bounces followed by negative chatter stay
 *   InputKeyDown.
 * - During active upward scrolling (within momentum_ms of a confirmed +1 entry),
 *   at most one consecutive ambiguous heavy-chatter burst preserves upward
 *   direction; clean negative clicks always reverse immediately.
 * - During continuous turning without an idle_ms pause, repeats one step every
 *   repeat_ms in the latched direction.
 *
 * Instances are not internally synchronized and must be accessed from a single thread.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Default quiet time (ms) required to finish a click burst and re-arm. */
#define INPUT_ENCODER_FILTER_DEFAULT_IDLE_MS (150U)

/** Default repeat interval (ms) during continuous turning (0 disables repeat). */
#define INPUT_ENCODER_FILTER_DEFAULT_REPEAT_MS (240U)

/** Default upward momentum window (ms) for one ambiguous heavy-chatter burst (0 disables). */
#define INPUT_ENCODER_FILTER_DEFAULT_MOMENTUM_MS (700U)

/** Maximum allowed idle quiet time in milliseconds. */
#define INPUT_ENCODER_FILTER_MAX_IDLE_MS (1000U)

/** Maximum allowed continuous repeat interval in milliseconds. */
#define INPUT_ENCODER_FILTER_MAX_REPEAT_MS (2000U)

/** Maximum allowed upward momentum window in milliseconds. */
#define INPUT_ENCODER_FILTER_MAX_MOMENTUM_MS (3000U)

/**
 * @brief Runtime configuration for an InputEncoderFilter instance.
 */
typedef struct {
    uint32_t idle_ms; /**< Quiet time (ms) to end a burst; 0 disables filter (stock pass-through) */
    uint32_t repeat_ms; /**< Repeat interval (ms) during continuous turning; 0 disables repeat */
    uint32_t
        momentum_ms; /**< Window (ms) to preserve UP across one heavy-chatter burst; 0 disables */
} InputEncoderFilterConfig;

/**
 * @brief Outcome of feeding or flushing an InputEncoderFilter.
 */
typedef enum {
    InputEncoderFilterResultNone, /**< Buffering pending burst or idle timer completed */
    InputEncoderFilterResultEmitUp, /**< Emit one upward (positive) encoder step */
    InputEncoderFilterResultEmitDown, /**< Emit one downward (negative) encoder step */
    InputEncoderFilterResultDropChatter, /**< Swallowed chatter packet inside an active burst */
    InputEncoderFilterResultMax, /**< Enum upper bound for validation and table sizing */
} InputEncoderFilterResult;

/**
 * @brief Detailed result produced by input_encoder_filter_feed() and input_encoder_filter_flush().
 */
typedef struct {
    InputEncoderFilterResult result; /**< Classification of this filter step */
    uint32_t step_count; /**< Number of steps to emit (1 for EmitUp/EmitDown, 0 otherwise) */
    int32_t detail; /**< Signed delta or latched direction metadata for diagnostics */
    uint32_t timer_ms; /**< Next one-shot timer period in ms (0 stops timer) */
    bool should_update_timer; /**< True when caller must apply timer_ms to its one-shot timer */
} InputEncoderFilterOutput;

/**
 * @brief State of an InputEncoderFilter instance.
 *
 * Caller owns the storage and must initialize it via input_encoder_filter_init().
 */
typedef struct {
    InputEncoderFilterConfig config; /**< Active filter configuration */
    bool is_burst_active; /**< True while a click/spin burst is active */
    bool is_emitted; /**< True once the active burst has emitted its initial step */
    int8_t latched_dir; /**< Latched direction for the active burst: -1, 0, or +1 */
    uint32_t burst_start_ms; /**< Timestamp (ms) of the first packet in the active burst */
    uint32_t last_packet_ms; /**< Timestamp (ms) of the latest raw packet in the active burst */
    uint32_t last_emit_ms; /**< Timestamp (ms) of the most recent emitted step */
    int16_t last_delta; /**< Most recent raw delta seen in the active burst */
    int16_t min_delta; /**< Most negative raw delta seen in the active burst */
    int32_t positive_delta_sum; /**< Sum of positive raw deltas seen in the active burst */
    uint32_t packet_count; /**< Number of raw packets seen in the active burst */
    int8_t last_confirmed_dir; /**< Direction of the last confirmed click: -1, 0, or +1 */
    uint32_t last_confirmed_ms; /**< Timestamp (ms) of the last confirmed click */
    bool is_momentum_used; /**< True if momentum already rescued one consecutive chatter burst */
    uint32_t emitted_count; /**< Total emitted steps since initialization */
    uint32_t dropped_chatter_count; /**< Total chatter packets dropped since initialization */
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
 * @brief Reset transient burst and momentum state while preserving configuration and statistics.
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
 * When idle_ms == 0, every non-zero packet emits one step immediately in its own sign.
 * Otherwise, positive-entry bursts emit immediately and suppress chatter until idle_ms
 * of silence, while negative-entry bursts briefly inspect trailing edges before emitting.
 * When output.should_update_timer is true, the caller must restart its one-shot timer for
 * output.timer_ms milliseconds (or stop it if output.timer_ms == 0).
 *
 * @param[in,out] instance pointer to the filter instance
 * @param[in] delta raw signed encoder delta from hardware (0 is ignored)
 * @param[in] now_ms current monotonic timestamp in milliseconds
 * @returns filter decision, step count, and timer update instructions
 */
InputEncoderFilterOutput
    input_encoder_filter_feed(InputEncoderFilter* instance, int16_t delta, uint32_t now_ms);

/**
 * @brief Handle expiration of the one-shot burst/decision timer.
 *
 * If a negative-entry burst is still pending decision, resolves and emits its direction
 * and arms the remaining quiet-time guard if needed. Once the burst has already emitted
 * and the quiet-time guard expires, closes the burst and re-arms for the next click.
 *
 * @param[in,out] instance pointer to the filter instance
 * @param[in] now_ms current monotonic timestamp in milliseconds
 * @returns filter decision, step count, and timer update instructions
 */
InputEncoderFilterOutput input_encoder_filter_flush(InputEncoderFilter* instance, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
