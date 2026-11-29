#include "input_encoder_filter.h"

#include <furi.h>
#include <string.h>

InputEncoderFilterConfig input_encoder_filter_default_config(void) {
    const InputEncoderFilterConfig config = {
        .settle_ms = INPUT_ENCODER_FILTER_DEFAULT_SETTLE_MS,
        .reversal_lockout_ms = INPUT_ENCODER_FILTER_DEFAULT_REVERSAL_LOCKOUT_MS,
        .reversal_confirm_steps = INPUT_ENCODER_FILTER_DEFAULT_REVERSAL_CONFIRM_STEPS,
    };

    return config;
}

void input_encoder_filter_reset_state(InputEncoderFilter* instance) {
    furi_check(instance);

    instance->pending_steps = 0;
    instance->is_settle_active = false;
    instance->last_dir = 0;
    instance->last_emit_ms = 0;
    instance->reverse_streak = 0;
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

static bool input_encoder_filter_accept_single_step(
    InputEncoderFilter* instance,
    int8_t dir,
    uint32_t now_ms) {
    furi_assert(instance);
    furi_assert(dir == 1 || dir == -1);

    bool is_accepted = false;

    if(instance->last_dir == 0 || dir == instance->last_dir) {
        instance->reverse_streak = 0;
        is_accepted = true;
    } else {
        const uint32_t elapsed_ms = now_ms - instance->last_emit_ms;
        if(elapsed_ms >= instance->config.reversal_lockout_ms) {
            instance->reverse_streak = 0;
            is_accepted = true;
        } else if(instance->config.reversal_confirm_steps > 0) {
            instance->reverse_streak++;
            if(instance->reverse_streak >= instance->config.reversal_confirm_steps) {
                instance->reverse_streak = 0;
                is_accepted = true;
            }
        }
    }

    if(is_accepted) {
        instance->last_dir = dir;
        instance->last_emit_ms = now_ms;
        instance->emitted_count++;
    } else {
        instance->dropped_reverse_count++;
    }

    return is_accepted;
}

static InputEncoderFilterOutput input_encoder_filter_evaluate_steps(
    InputEncoderFilter* instance,
    int32_t net_steps,
    uint32_t now_ms) {
    furi_assert(instance);
    furi_assert(net_steps != 0);

    const int8_t dir = (net_steps > 0) ? 1 : -1;
    const uint32_t total_steps = (uint32_t)((net_steps > 0) ? net_steps : -net_steps);
    uint32_t emitted_steps = 0;

    for(uint32_t i = 0; i < total_steps; i++) {
        if(input_encoder_filter_accept_single_step(instance, dir, now_ms)) {
            emitted_steps++;
        }
    }

    InputEncoderFilterOutput output = {
        .result = InputEncoderFilterResultDropReverse,
        .step_count = emitted_steps,
        .net_steps = net_steps,
        .should_start_timer = false,
    };

    if(emitted_steps > 0) {
        output.result = (dir > 0) ? InputEncoderFilterResultEmitUp :
                                    InputEncoderFilterResultEmitDown;
    }

    return output;
}

InputEncoderFilterOutput
    input_encoder_filter_feed(InputEncoderFilter* instance, int16_t delta, uint32_t now_ms) {
    furi_check(instance);

    InputEncoderFilterOutput output = {
        .result = InputEncoderFilterResultNone,
        .step_count = 0,
        .net_steps = 0,
        .should_start_timer = false,
    };

    do {
        if(delta == 0) {
            break;
        }

        const int32_t step = (delta > 0) ? 1 : -1;

        if(instance->config.settle_ms == 0) {
            output = input_encoder_filter_evaluate_steps(instance, step, now_ms);
            break;
        }

        instance->pending_steps += step;
        if(!instance->is_settle_active) {
            instance->is_settle_active = true;
            output.should_start_timer = true;
        }
    } while(false);

    return output;
}

InputEncoderFilterOutput
    input_encoder_filter_flush(InputEncoderFilter* instance, uint32_t now_ms) {
    furi_check(instance);

    InputEncoderFilterOutput output = {
        .result = InputEncoderFilterResultNone,
        .step_count = 0,
        .net_steps = 0,
        .should_start_timer = false,
    };

    do {
        if(!instance->is_settle_active) {
            break;
        }

        const int32_t net_steps = instance->pending_steps;
        instance->pending_steps = 0;
        instance->is_settle_active = false;

        if(net_steps == 0) {
            instance->dropped_cancel_count++;
            output.result = InputEncoderFilterResultDropCancel;
            break;
        }

        output = input_encoder_filter_evaluate_steps(instance, net_steps, now_ms);
    } while(false);

    return output;
}
