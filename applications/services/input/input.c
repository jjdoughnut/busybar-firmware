#include "input_i.h"
#include "input_common_f64.h"

#include <furi.h>
#include <toolbox/api_lock.h>

#ifdef SRV_INTERCOM
#include <intercom/intercom.h>
#else /* SRV_INTERCOM */
#include <furi_hal_gpio.h>
#endif /* SRV_INTERCOM */

#define INPUT_PRESS_TICKS               150
#define INPUT_LONG_PRESS_COUNTS         2
#define INPUT_SWITCH_STARTUP_TIMEOUT_MS 1500

#define INPUT_FALLBACK_POLL_PERIOD_MS 10
#define INPUT_FALLBACK_DEBOUNCE_TICKS 5

#define INPUT_KEY_PRESS(key)   (1UL << key)
#define INPUT_KEY_RELEASE(key) (1UL << (key + InputKeyMAX))

#define INPUT_REQUEST_QUEUE_SIZE 4
#define INPUT_ENCODER_QUEUE_SIZE 32

/** Input pin state */
typedef struct {
    FuriEventLoopTimer* press_timer;
    volatile uint32_t sequence;
    InputKey key;
    volatile uint8_t press_counter;
    Input* input;
} InputPinState;

/** Input state */
struct Input {
    FuriPubSub* event_pubsub;
    FuriState* switch_pos;
    FuriEventLoop* event_loop;
    FuriEventLoopTimer* switch_startup_timer;
    InputPinState* pin_states;
    volatile uint32_t sequence;

    FuriMessageQueue* encoder_queue;
    FuriEventLoopTimer* encoder_settle_timer;
    FuriMutex* encoder_mutex;
    FuriPubSub* encoder_debug_pubsub;
    EncoderFilter encoder_filter;

#ifndef SRV_INTERCOM
    size_t fallback_debounce_count;
    bool fallback_is_button_pressed;
#endif /* SRV_INTERCOM */
};

const char* input_get_key_name(InputKey key) {
    switch(key) {
    case InputKeyUp:
        return "InputKeyUp";
    case InputKeyDown:
        return "InputKeyDown";
    case InputKeyRight:
        return "InputKeyRight";
    case InputKeyLeft:
        return "InputKeyLeft";
    case InputKeyOk:
        return "InputKeyOk";
    case InputKeyBack:
        return "InputKeyBack";
    case InputKeyStart:
        return "InputKeyStart";
    case InputKeyBusy:
        return "InputKeyBusy";
    case InputKeyCustom:
        return "InputKeyCustom";
    case InputKeyOff:
        return "InputKeyOff";
    case InputKeyApps:
        return "InputKeyApps";
    case InputKeySettings:
        return "InputKeySettings";
    default:
        furi_crash();
    }
}

const char* input_get_type_name(InputType type) {
    switch(type) {
    case InputTypePress:
        return "InputTypePress";
    case InputTypeRelease:
        return "InputTypeRelease";
    case InputTypeShort:
        return "InputTypeShort";
    case InputTypeLong:
        return "InputTypeLong";
    case InputTypeRepeat:
        return "InputTypeRepeat";
    default:
        furi_crash();
    }
}

#define INPUT_BUTTON_RANGE_START InputKeyOk
#define INPUT_BUTTON_RANGE_END   InputKeyStart
#define INPUT_SWITCH_RANGE_START InputKeyBusy
#define INPUT_SWITCH_RANGE_END   InputKeySettings

static void input_update_absolute_state(Input* input, InputEvent* event) {
    InputKey key = event->key;
    InputType type = event->type;
    furi_check(type == InputTypePress || type == InputTypeRelease);

    if(key >= INPUT_SWITCH_RANGE_START && key <= INPUT_SWITCH_RANGE_END) {
        if(type == InputTypePress) {
            InputSwitchPosition pos = key - INPUT_SWITCH_RANGE_START;
            furi_state_set(input->switch_pos, &pos);
        }
    }
}

static void input_switch_startup_timer_callback(void* context) {
    Input* input = context;

    InputSwitchPosition current_pos;
    furi_state_get(input->switch_pos, &current_pos);

    if(current_pos == InputSwitchPositionMAX) {
        InputSwitchPosition pos = InputSwitchPositionBusy;
        furi_state_set(input->switch_pos, &pos);
    }
}

static void input_press_timer_callback(void* context) {
    InputPinState* state = context;
    Input* input = state->input;

    InputEvent event;

    event.sequence_source = INPUT_SEQUENCE_SOURCE_HARDWARE;
    event.sequence_number = state->sequence;
    event.key = state->key;

    state->press_counter++;

    if(state->press_counter == INPUT_LONG_PRESS_COUNTS) {
        event.type = InputTypeLong;
        furi_pubsub_publish(input->event_pubsub, &event);

    } else if(state->press_counter > INPUT_LONG_PRESS_COUNTS) {
        state->press_counter--;
        event.type = InputTypeRepeat;
        furi_pubsub_publish(input->event_pubsub, &event);
    }
}

static void input_custom_event_callback(uint32_t events, void* context) {
    Input* input = context;

    for(size_t i = 0; i < InputKeyMAX; i++) {
        InputPinState* state = &input->pin_states[i];

        InputEvent event;
        event.sequence_source = INPUT_SEQUENCE_SOURCE_HARDWARE;
        event.key = i;

        if(events & INPUT_KEY_PRESS(i)) {
            input->sequence++;

            state->sequence = input->sequence;

            event.sequence_number = state->sequence;
            event.type = InputTypePress;

            furi_event_loop_timer_start(state->press_timer, INPUT_PRESS_TICKS);

            input_update_absolute_state(input, &event);
            furi_pubsub_publish(input->event_pubsub, &event);
        }

        if(events & INPUT_KEY_RELEASE(i)) {
            event.sequence_number = state->sequence;

            furi_event_loop_timer_stop(state->press_timer);

            if(state->press_counter < INPUT_LONG_PRESS_COUNTS) {
                event.type = InputTypeShort;
                furi_pubsub_publish(input->event_pubsub, &event);
            }

            state->press_counter = 0;
            event.type = InputTypeRelease;

            input_update_absolute_state(input, &event);
            furi_pubsub_publish(input->event_pubsub, &event);
        }
    }
}

static uint32_t input_now_ms(void) {
    return (uint32_t)(((uint64_t)furi_get_tick() * 1000ULL) / furi_kernel_get_tick_frequency());
}

static void input_encoder_publish_debug(
    Input* input,
    InputEncoderDebugEventType type,
    int32_t delta,
    uint32_t now_ms) {
    InputEncoderDebugEvent debug_event = {
        .type = type,
        .delta = delta,
        .tick_ms = now_ms,
    };
    furi_pubsub_publish(input->encoder_debug_pubsub, &debug_event);
}

static void input_encoder_apply_result(
    Input* input,
    EncoderFilterResult result,
    int32_t delta,
    uint32_t now_ms) {
    switch(result) {
    case EncoderFilterResultEmitUp:
        input_encoder_publish_debug(input, InputEncoderDebugEventEmitUp, delta, now_ms);
        input_key_toggle(input, InputKeyUp);
        break;
    case EncoderFilterResultEmitDown:
        input_encoder_publish_debug(input, InputEncoderDebugEventEmitDown, delta, now_ms);
        input_key_toggle(input, InputKeyDown);
        break;
    case EncoderFilterResultDropCancel:
        input_encoder_publish_debug(input, InputEncoderDebugEventDropCancel, delta, now_ms);
        break;
    case EncoderFilterResultDropReverse:
        input_encoder_publish_debug(input, InputEncoderDebugEventDropReverse, delta, now_ms);
        break;
    case EncoderFilterResultNone:
        break;
    }
}

static void input_encoder_queue_callback(FuriEventLoopObject* object, void* context) {
    Input* input = context;
    furi_assert(object == input->encoder_queue);

    int16_t delta = 0;
    if(furi_message_queue_get(input->encoder_queue, &delta, 0) != FuriStatusOk) {
        return;
    }

    const uint32_t now_ms = input_now_ms();
    input_encoder_publish_debug(input, InputEncoderDebugEventRaw, delta, now_ms);

    bool start_timer = false;
    uint32_t settle_ms = 0;

    furi_check(furi_mutex_acquire(input->encoder_mutex, FuriWaitForever) == FuriStatusOk);
    const EncoderFilterResult result =
        encoder_filter_feed(&input->encoder_filter, delta, now_ms, &start_timer);
    settle_ms = input->encoder_filter.config.settle_ms;
    furi_check(furi_mutex_release(input->encoder_mutex) == FuriStatusOk);

    if(start_timer) {
        const uint32_t ticks = furi_ms_to_ticks(settle_ms);
        furi_event_loop_timer_start(input->encoder_settle_timer, ticks > 0 ? ticks : 1);
    }

    input_encoder_apply_result(input, result, delta, now_ms);
}

static void input_encoder_settle_timer_callback(void* context) {
    Input* input = context;
    const uint32_t now_ms = input_now_ms();

    int32_t net_delta = 0;
    furi_check(furi_mutex_acquire(input->encoder_mutex, FuriWaitForever) == FuriStatusOk);
    const EncoderFilterResult result =
        encoder_filter_flush(&input->encoder_filter, now_ms, &net_delta);
    furi_check(furi_mutex_release(input->encoder_mutex) == FuriStatusOk);

    input_encoder_apply_result(input, result, net_delta, now_ms);
}

#ifdef SRV_INTERCOM
static void input_intercom_rx_callback(const void* data, size_t data_size, void* context) {
    furi_assert(context);
    furi_assert(data_size == sizeof(InputCommonEvent));

    Input* input = context;
    const InputCommonEvent* event = data;

    if(event->device == InputDeviceButton) {
        const InputKey key = event->button_event.button + InputKeyOk;

        if(event->button_event.action == InputActionPress) {
            input_key_press(input, key);
        } else {
            input_key_release(input, key);
        }

    } else if(event->device == InputDeviceSwitch) {
        const InputKey key = event->switch_position + InputKeyBusy;
        input_key_toggle(input, key);

    } else if(event->device == InputDeviceEncoder) {
        const int16_t delta = event->encoder_delta;
        furi_message_queue_put(input->encoder_queue, &delta, 0);
    }
}
#else /* SRV_INTERCOM */
static void input_fallback_timer_callback(void* context) {
    Input* input = context;

    bool is_pressed = furi_hal_gpio_read(&gpio_fallback_confirm);
    bool is_changing = false;

    if(is_pressed) {
        if(input->fallback_debounce_count < INPUT_FALLBACK_DEBOUNCE_TICKS) {
            input->fallback_debounce_count++;
            is_changing = true;
        }
    } else if(input->fallback_debounce_count > 0) {
        input->fallback_debounce_count--;
        is_changing = true;
    }

    if(!is_changing && input->fallback_is_button_pressed != is_pressed) {
        input->fallback_is_button_pressed = is_pressed;

        if(is_pressed) {
            input_key_press(input, InputKeyOk);
        } else {
            input_key_release(input, InputKeyOk);
        }
    }
}
#endif /* SRV_INTERCOM */

int32_t input_srv(void* p) {
    UNUSED(p);

    Input* input = malloc(sizeof(Input));
    input->event_pubsub = furi_pubsub_alloc();
    input->event_loop = furi_event_loop_alloc();

    input->encoder_queue = furi_message_queue_alloc(INPUT_ENCODER_QUEUE_SIZE, sizeof(int16_t));
    input->encoder_mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    input->encoder_debug_pubsub = furi_pubsub_alloc();
    encoder_filter_init(&input->encoder_filter, NULL);
    input->encoder_settle_timer = furi_event_loop_timer_alloc(
        input->event_loop, input_encoder_settle_timer_callback, FuriEventLoopTimerTypeOnce, input);

    furi_record_create(RECORD_INPUT_EVENTS, input->event_pubsub);

    input->pin_states = malloc(sizeof(InputPinState) * InputKeyMAX);

    for(size_t i = 0; i < InputKeyMAX; i++) {
        InputPinState* state = &input->pin_states[i];

        state->input = input;
        state->key = i;
        state->press_timer = furi_event_loop_timer_alloc(
            input->event_loop, input_press_timer_callback, FuriEventLoopTimerTypePeriodic, state);
        state->press_counter = 0;
    }

    furi_event_loop_set_custom_event_callback(
        input->event_loop, input_custom_event_callback, input);
    furi_event_loop_subscribe_message_queue(
        input->event_loop,
        input->encoder_queue,
        FuriEventLoopEventIn,
        input_encoder_queue_callback,
        input);

    input->switch_pos = furi_state_alloc(sizeof(InputSwitchPosition));
    InputSwitchPosition position = InputSwitchPositionMAX;
    furi_state_set(input->switch_pos, &position);

    input->switch_startup_timer = furi_event_loop_timer_alloc(
        input->event_loop, input_switch_startup_timer_callback, FuriEventLoopTimerTypeOnce, input);
    furi_event_loop_timer_start(input->switch_startup_timer, INPUT_SWITCH_STARTUP_TIMEOUT_MS);

    furi_record_create(RECORD_INPUT, input);

#ifdef SRV_INTERCOM
    Intercom* intercom = furi_record_open(RECORD_INTERCOM);
    intercom_channel_open(intercom, IntercomChannelIdInput, input_intercom_rx_callback, input);
#else /* SRV_INTERCOM */
    /* we assume, audio isn't used by running firmware */
    furi_hal_gpio_init(&gpio_fallback_confirm, GpioModeInput, GpioPullNo, GpioSpeedLow);

    furi_event_loop_timer_start(
        furi_event_loop_timer_alloc(
            input->event_loop,
            input_fallback_timer_callback,
            FuriEventLoopTimerTypePeriodic,
            input),
        INPUT_FALLBACK_POLL_PERIOD_MS);
#endif /* SRV_INTERCOM */

    furi_event_loop_run(input->event_loop);

    return 0;
}

// ==========
// Public API
// ==========

void input_key_press(Input* input, InputKey key) {
    furi_check(input);
    furi_event_loop_set_custom_event(input->event_loop, INPUT_KEY_PRESS(key));
}

void input_key_release(Input* input, InputKey key) {
    furi_check(input);
    furi_event_loop_set_custom_event(input->event_loop, INPUT_KEY_RELEASE(key));
}

void input_key_toggle(Input* input, InputKey key) {
    furi_check(input);
    furi_event_loop_set_custom_event(
        input->event_loop, INPUT_KEY_PRESS(key) | INPUT_KEY_RELEASE(key));
}

FuriState* input_get_switch_pos(Input* input) {
    furi_check(input);
    return input->switch_pos;
}

// ============
// Internal API
// ============

void input_encoder_filter_get_status(Input* input, InputEncoderFilterStatus* status) {
    furi_check(input);
    furi_check(status);

    furi_check(furi_mutex_acquire(input->encoder_mutex, FuriWaitForever) == FuriStatusOk);
    status->config = input->encoder_filter.config;
    status->emitted_count = input->encoder_filter.emitted_count;
    status->dropped_cancel_count = input->encoder_filter.dropped_cancel_count;
    status->dropped_reverse_count = input->encoder_filter.dropped_reverse_count;
    furi_check(furi_mutex_release(input->encoder_mutex) == FuriStatusOk);
}

void input_encoder_filter_set_config(Input* input, const EncoderFilterConfig* config) {
    furi_check(input);
    furi_check(config);

    furi_check(furi_mutex_acquire(input->encoder_mutex, FuriWaitForever) == FuriStatusOk);
    encoder_filter_set_config(&input->encoder_filter, config);
    furi_check(furi_mutex_release(input->encoder_mutex) == FuriStatusOk);
}

void input_encoder_filter_reset_defaults(Input* input) {
    furi_check(input);

    furi_check(furi_mutex_acquire(input->encoder_mutex, FuriWaitForever) == FuriStatusOk);
    encoder_filter_init(&input->encoder_filter, NULL);
    furi_check(furi_mutex_release(input->encoder_mutex) == FuriStatusOk);
}

FuriPubSub* input_get_encoder_debug_pubsub(Input* input) {
    furi_check(input);
    return input->encoder_debug_pubsub;
}
