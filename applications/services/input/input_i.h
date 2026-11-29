#pragma once

#include "input.h"
#include "input_encoder_filter.h"

#include <toolbox/api_lock.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TAG "Input"

#define INPUT_REQUEST_QUEUE_SIZE (4U)
#define INPUT_ENCODER_QUEUE_SIZE (32U)

typedef enum {
    InputEncoderDebugEventTypeRaw,
    InputEncoderDebugEventTypeEmitUp,
    InputEncoderDebugEventTypeEmitDown,
    InputEncoderDebugEventTypeDropCancel,
    InputEncoderDebugEventTypeDropReverse,
    InputEncoderDebugEventTypeMax,
} InputEncoderDebugEventType;

typedef struct {
    InputEncoderDebugEventType type;
    int32_t net_steps;
    uint32_t step_count;
    uint32_t tick_ms;
} InputEncoderDebugEvent;

typedef struct {
    InputEncoderFilterConfig config;
    uint32_t emitted_count;
    uint32_t dropped_cancel_count;
    uint32_t dropped_reverse_count;
} InputEncoderFilterStatus;

typedef enum {
    InputApiMessageTypeEncoderGetStatus,
    InputApiMessageTypeEncoderSetConfig,
    InputApiMessageTypeEncoderResetDefaults,
    InputApiMessageTypeMax,
} InputApiMessageType;

typedef struct {
    InputEncoderFilterStatus* out_status;
} InputApiMessageEncoderGetStatus;

typedef struct {
    const InputEncoderFilterConfig* config;
} InputApiMessageEncoderSetConfig;

typedef struct {
    InputApiMessageType type;
    FuriApiLock api_lock;
    union {
        InputApiMessageEncoderGetStatus encoder_get_status;
        InputApiMessageEncoderSetConfig encoder_set_config;
    } data;
} InputApiMessage;

typedef struct {
    FuriEventLoopTimer* press_timer;
    volatile uint32_t sequence;
    InputKey key;
    volatile uint8_t press_counter;
    Input* input;
} InputPinState;

struct Input {
    FuriPubSub* event_pubsub;
    FuriState* switch_pos;
    FuriEventLoop* event_loop;
    FuriEventLoopTimer* switch_startup_timer;
    InputPinState* pin_states;
    volatile uint32_t sequence;

    FuriMessageQueue* api_queue;
    FuriMessageQueue* encoder_queue;
    FuriEventLoopTimer* encoder_settle_timer;
    FuriPubSub* encoder_debug_pubsub;
    InputEncoderFilter encoder_filter;

#ifndef SRV_INTERCOM
    size_t fallback_debounce_count;
    bool fallback_is_button_pressed;
#endif /* SRV_INTERCOM */
};

// Encoder filter internal API
void input_get_encoder_filter_status(Input* instance, InputEncoderFilterStatus* out_status);

void input_set_encoder_filter_config(Input* instance, const InputEncoderFilterConfig* config);

void input_reset_encoder_filter_defaults(Input* instance);

FuriPubSub* input_get_encoder_debug_pubsub(const Input* instance);

#ifdef __cplusplus
}
#endif
