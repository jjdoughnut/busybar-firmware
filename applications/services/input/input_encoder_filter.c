#include "input_encoder_filter.h"

#include <furi.h>
#include <string.h>

/** Short decision wait (ms) for a lone clean -1 or trailing +1 exit edge (~1.8 QEI ticks). */
#define INPUT_ENCODER_FILTER_EARLY_DECIDE_MS (50U)

/** Quiet wait (ms) before deciding a noisy negative-entry burst (~3.5 QEI ticks). */
#define INPUT_ENCODER_FILTER_NOISY_DECIDE_MS (100U)

/** Negative delta magnitude at or below which a packet indicates contact chatter. */
#define INPUT_ENCODER_FILTER_CHATTER_DELTA_THRESHOLD (-4)

/** Positive delta sum inside one burst that unambiguously confirms upward motion. */
#define INPUT_ENCODER_FILTER_POSITIVE_CONFIRM_SUM (2)

static uint32_t input_encoder_filter_min_u32(uint32_t first, uint32_t second) {
    return (first < second) ? first : second;
}

static uint32_t input_encoder_filter_pending_timer_ms(const InputEncoderFilter* instance) {
    furi_assert(instance);

    uint32_t delay_ms = 0U;
    if(instance->config.idle_ms > 0U) {
        const bool is_clean_single_down =
            (instance->packet_count == 1U && instance->last_delta == -1);
        const bool has_positive_exit = (instance->last_delta > 0);

        if(is_clean_single_down || has_positive_exit) {
            delay_ms = input_encoder_filter_min_u32(
                INPUT_ENCODER_FILTER_EARLY_DECIDE_MS, instance->config.idle_ms);
        } else {
            delay_ms = input_encoder_filter_min_u32(
                INPUT_ENCODER_FILTER_NOISY_DECIDE_MS, instance->config.idle_ms);
        }
    }

    return delay_ms;
}

static int8_t
    input_encoder_filter_decide_pending_direction(InputEncoderFilter* instance, uint32_t now_ms) {
    furi_assert(instance);

    int8_t chosen_dir = -1;

    if(instance->positive_delta_sum >= INPUT_ENCODER_FILTER_POSITIVE_CONFIRM_SUM) {
        // Multiple forward edges (or +2) inside one burst unambiguously confirm upward rotation.
        chosen_dir = 1;
        instance->last_confirmed_dir = 1;
        instance->last_confirmed_ms = now_ms;
        instance->is_momentum_used = false;
    } else if(instance->last_delta > 0) {
        // Clean forward exit edge after mid-click chatter.
        // Emit UP, but do not refresh confirmed UP momentum from an exit-only guess.
        chosen_dir = 1;
        instance->is_momentum_used = false;
    } else {
        const bool is_heavy_chatter =
            (instance->min_delta <= INPUT_ENCODER_FILTER_CHATTER_DELTA_THRESHOLD);
        const uint32_t since_confirmed_ms = instance->burst_start_ms - instance->last_confirmed_ms;

        if(instance->config.momentum_ms > 0U && is_heavy_chatter &&
           instance->last_confirmed_dir == 1 && !instance->is_momentum_used &&
           since_confirmed_ms < instance->config.momentum_ms) {
            chosen_dir = 1;
            // Only consume the one-shot blind momentum token when no +1 edge appeared at all.
            if(instance->positive_delta_sum == 0) {
                instance->is_momentum_used = true;
            }
        } else {
            chosen_dir = -1;
            instance->last_confirmed_dir = -1;
            instance->last_confirmed_ms = now_ms;
            instance->is_momentum_used = false;
        }
    }

    return chosen_dir;
}

static InputEncoderFilterOutput
    input_encoder_filter_make_emit(int8_t dir, int32_t detail, uint32_t timer_ms) {
    const InputEncoderFilterOutput output = {
        .result = (dir > 0) ? InputEncoderFilterResultEmitUp : InputEncoderFilterResultEmitDown,
        .step_count = 1U,
        .detail = detail,
        .timer_ms = timer_ms,
        .should_update_timer = true,
    };

    return output;
}

InputEncoderFilterConfig input_encoder_filter_default_config(void) {
    const InputEncoderFilterConfig config = {
        .idle_ms = INPUT_ENCODER_FILTER_DEFAULT_IDLE_MS,
        .repeat_ms = INPUT_ENCODER_FILTER_DEFAULT_REPEAT_MS,
        .momentum_ms = INPUT_ENCODER_FILTER_DEFAULT_MOMENTUM_MS,
    };

    return config;
}

void input_encoder_filter_reset_state(InputEncoderFilter* instance) {
    furi_check(instance);

    instance->is_burst_active = false;
    instance->is_emitted = false;
    instance->latched_dir = 0;
    instance->burst_start_ms = 0U;
    instance->last_packet_ms = 0U;
    instance->last_emit_ms = 0U;
    instance->last_delta = 0;
    instance->min_delta = 0;
    instance->positive_delta_sum = 0;
    instance->packet_count = 0U;
    instance->last_confirmed_dir = 0;
    instance->last_confirmed_ms = 0U;
    instance->is_momentum_used = false;
}

void input_encoder_filter_init(
    InputEncoderFilter* instance,
    const InputEncoderFilterConfig* config) {
    furi_check(instance);

    memset(instance, 0, sizeof(*instance));
    if(config) {
        instance->config = *config;
    } else {
        instance->config = input_encoder_filter_default_config();
    }
}

void input_encoder_filter_set_config(
    InputEncoderFilter* instance,
    const InputEncoderFilterConfig* config) {
    furi_check(instance);
    furi_check(config);

    instance->config = *config;
    input_encoder_filter_reset_state(instance);
}

InputEncoderFilterOutput
    input_encoder_filter_feed(InputEncoderFilter* instance, int16_t delta, uint32_t now_ms) {
    furi_check(instance);

    InputEncoderFilterOutput output = {
        .result = InputEncoderFilterResultNone,
        .step_count = 0U,
        .detail = delta,
        .timer_ms = 0U,
        .should_update_timer = false,
    };

    do {
        if(delta == 0) {
            break;
        }

        if(instance->config.idle_ms == 0U) {
            const int8_t dir = (delta > 0) ? 1 : -1;
            instance->emitted_count++;
            output = input_encoder_filter_make_emit(dir, delta, 0U);
            break;
        }

        if(instance->is_burst_active &&
           (now_ms - instance->last_packet_ms) >= instance->config.idle_ms) {
            instance->is_burst_active = false;
            instance->is_emitted = false;
        }

        if(!instance->is_burst_active) {
            instance->is_burst_active = true;
            instance->burst_start_ms = now_ms;
            instance->last_packet_ms = now_ms;
            instance->last_delta = delta;
            instance->min_delta = delta;
            instance->positive_delta_sum = (delta > 0) ? delta : 0;
            instance->packet_count = 1U;

            if(delta > 0) {
                instance->is_emitted = true;
                instance->latched_dir = 1;
                instance->last_emit_ms = now_ms;
                instance->last_confirmed_dir = 1;
                instance->last_confirmed_ms = now_ms;
                instance->is_momentum_used = false;
                instance->emitted_count++;
                output = input_encoder_filter_make_emit(1, delta, instance->config.idle_ms);
            } else {
                instance->is_emitted = false;
                instance->latched_dir = 0;
                output.timer_ms = input_encoder_filter_pending_timer_ms(instance);
                output.should_update_timer = true;
            }
            break;
        }

        // Continuation of an active burst
        instance->last_packet_ms = now_ms;
        instance->last_delta = delta;
        instance->packet_count++;
        if(delta < instance->min_delta) {
            instance->min_delta = delta;
        }
        if(delta > 0) {
            instance->positive_delta_sum += delta;
        }

        if(instance->is_emitted) {
            if(instance->config.repeat_ms > 0U &&
               (now_ms - instance->last_emit_ms) >= instance->config.repeat_ms) {
                instance->last_emit_ms = now_ms;
                if(instance->latched_dir > 0 && instance->last_confirmed_dir == 1) {
                    instance->last_confirmed_ms = now_ms;
                }
                instance->emitted_count++;
                output = input_encoder_filter_make_emit(
                    instance->latched_dir, instance->latched_dir, instance->config.idle_ms);
            } else {
                instance->dropped_chatter_count++;
                output.result = InputEncoderFilterResultDropChatter;
                output.timer_ms = instance->config.idle_ms;
                output.should_update_timer = true;
            }
            break;
        }

        // Negative-entry burst still pending decision during continuous turning
        if(instance->config.repeat_ms > 0U &&
           (now_ms - instance->burst_start_ms) >= instance->config.repeat_ms) {
            const int8_t chosen_dir =
                input_encoder_filter_decide_pending_direction(instance, now_ms);
            instance->is_emitted = true;
            instance->latched_dir = chosen_dir;
            instance->last_emit_ms = now_ms;
            instance->emitted_count++;
            output =
                input_encoder_filter_make_emit(chosen_dir, chosen_dir, instance->config.idle_ms);
            break;
        }

        instance->dropped_chatter_count++;
        output.result = InputEncoderFilterResultDropChatter;
        output.timer_ms = input_encoder_filter_pending_timer_ms(instance);
        output.should_update_timer = true;
    } while(false);

    return output;
}

InputEncoderFilterOutput
    input_encoder_filter_flush(InputEncoderFilter* instance, uint32_t now_ms) {
    furi_check(instance);

    InputEncoderFilterOutput output = {
        .result = InputEncoderFilterResultNone,
        .step_count = 0U,
        .detail = 0,
        .timer_ms = 0U,
        .should_update_timer = false,
    };

    do {
        if(!instance->is_burst_active) {
            break;
        }

        if(!instance->is_emitted) {
            const int8_t chosen_dir =
                input_encoder_filter_decide_pending_direction(instance, now_ms);
            instance->is_emitted = true;
            instance->latched_dir = chosen_dir;
            instance->last_emit_ms = now_ms;
            instance->emitted_count++;

            const uint32_t elapsed_ms = now_ms - instance->last_packet_ms;
            uint32_t remaining_idle_ms = 0U;
            if(elapsed_ms < instance->config.idle_ms) {
                remaining_idle_ms = instance->config.idle_ms - elapsed_ms;
            } else {
                instance->is_burst_active = false;
                instance->is_emitted = false;
            }

            output = input_encoder_filter_make_emit(
                chosen_dir, instance->last_delta, remaining_idle_ms);
            break;
        }

        // Quiet guard expired after the burst already emitted
        instance->is_burst_active = false;
        instance->is_emitted = false;
        output.should_update_timer = true;
        output.timer_ms = 0U;
    } while(false);

    return output;
}
