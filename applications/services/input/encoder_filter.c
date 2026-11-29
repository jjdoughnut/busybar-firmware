#include "encoder_filter.h"

#include <stddef.h>
#include <string.h>

EncoderFilterConfig encoder_filter_default_config(void) {
    const EncoderFilterConfig config = {
        .settle_ms = ENCODER_FILTER_DEFAULT_SETTLE_MS,
        .reversal_lockout_ms = ENCODER_FILTER_DEFAULT_REVERSAL_LOCKOUT_MS,
        .reversal_confirm_steps = ENCODER_FILTER_DEFAULT_REVERSAL_CONFIRM_STEPS,
    };
    return config;
}

void encoder_filter_reset_state(EncoderFilter* filter) {
    filter->pending_delta = 0;
    filter->settle_active = false;
    filter->last_dir = 0;
    filter->last_emit_ms = 0;
    filter->reverse_streak = 0;
}

void encoder_filter_init(EncoderFilter* filter, const EncoderFilterConfig* config) {
    memset(filter, 0, sizeof(*filter));
    if(config) {
        filter->config = *config;
    } else {
        filter->config = encoder_filter_default_config();
    }
}

void encoder_filter_set_config(EncoderFilter* filter, const EncoderFilterConfig* config) {
    filter->config = *config;
    encoder_filter_reset_state(filter);
}

static EncoderFilterResult
    encoder_filter_evaluate_direction(EncoderFilter* filter, int8_t dir, uint32_t now_ms) {
    bool emit = false;

    if(filter->last_dir == 0 || dir == filter->last_dir) {
        filter->reverse_streak = 0;
        emit = true;
    } else {
        const uint32_t elapsed_ms = now_ms - filter->last_emit_ms;
        if(elapsed_ms >= filter->config.reversal_lockout_ms) {
            filter->reverse_streak = 0;
            emit = true;
        } else if(filter->config.reversal_confirm_steps > 0) {
            filter->reverse_streak++;
            if(filter->reverse_streak >= filter->config.reversal_confirm_steps) {
                filter->reverse_streak = 0;
                emit = true;
            }
        }
    }

    if(emit) {
        filter->last_dir = dir;
        filter->last_emit_ms = now_ms;
        filter->emitted_count++;
        return dir > 0 ? EncoderFilterResultEmitUp : EncoderFilterResultEmitDown;
    }

    filter->dropped_reverse_count++;
    return EncoderFilterResultDropReverse;
}

EncoderFilterResult encoder_filter_feed(
    EncoderFilter* filter,
    int16_t delta,
    uint32_t now_ms,
    bool* start_timer_out) {
    if(start_timer_out) {
        *start_timer_out = false;
    }

    if(delta == 0) {
        return EncoderFilterResultNone;
    }

    if(filter->config.settle_ms == 0) {
        return encoder_filter_evaluate_direction(filter, delta > 0 ? 1 : -1, now_ms);
    }

    filter->pending_delta += delta;
    if(!filter->settle_active) {
        filter->settle_active = true;
        if(start_timer_out) {
            *start_timer_out = true;
        }
    }

    return EncoderFilterResultNone;
}

EncoderFilterResult
    encoder_filter_flush(EncoderFilter* filter, uint32_t now_ms, int32_t* net_delta_out) {
    if(!filter->settle_active) {
        if(net_delta_out) {
            *net_delta_out = 0;
        }
        return EncoderFilterResultNone;
    }

    const int32_t net = filter->pending_delta;
    filter->pending_delta = 0;
    filter->settle_active = false;
    if(net_delta_out) {
        *net_delta_out = net;
    }

    if(net == 0) {
        filter->dropped_cancel_count++;
        return EncoderFilterResultDropCancel;
    }

    return encoder_filter_evaluate_direction(filter, net > 0 ? 1 : -1, now_ms);
}
