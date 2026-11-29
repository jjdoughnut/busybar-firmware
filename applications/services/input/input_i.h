/**
 * @file input_i.h
 * Internal Input service interfaces shared with input CLI commands.
 */
#pragma once

#include "input.h"
#include "encoder_filter.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    InputEncoderDebugEventRaw,
    InputEncoderDebugEventEmitUp,
    InputEncoderDebugEventEmitDown,
    InputEncoderDebugEventDropCancel,
    InputEncoderDebugEventDropReverse,
} InputEncoderDebugEventType;

typedef struct {
    InputEncoderDebugEventType type;
    int32_t delta;
    uint32_t tick_ms;
} InputEncoderDebugEvent;

typedef struct {
    EncoderFilterConfig config;
    uint32_t emitted_count;
    uint32_t dropped_cancel_count;
    uint32_t dropped_reverse_count;
} InputEncoderFilterStatus;

void input_encoder_filter_get_status(Input* input, InputEncoderFilterStatus* status);

void input_encoder_filter_set_config(Input* input, const EncoderFilterConfig* config);

void input_encoder_filter_reset_defaults(Input* input);

FuriPubSub* input_get_encoder_debug_pubsub(Input* input);

#ifdef __cplusplus
}
#endif
