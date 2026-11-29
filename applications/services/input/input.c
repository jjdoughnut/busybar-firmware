#include "input_i.h"
#include "input_common_f64.h"

#include <furi.h>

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
    Input* instance,
    InputEncoderDebugEventType type,
    int32_t net_steps,
    uint32_t step_count,
    uint32_t now_ms) {
    furi_assert(instance);

    InputEncoderDebugEvent debug_event = {
        .type = type,
        .net_steps = net_steps,
        .step_count = step_count,
        .tick_ms = now_ms,
    };
    furi_pubsub_publish(instance->encoder_debug_pubsub, &debug_event);
}

static void input_encoder_emit_steps(
    Input* instance,
    InputKey key,
    InputEncoderDebugEventType debug_type,
    const InputEncoderFilterOutput* output,
    uint32_t now_ms) {
    furi_assert(instance);
    furi_assert(output);

    input_encoder_publish_debug(
        instance, debug_type, output->net_steps, output->step_count, now_ms);

    const uint32_t toggle_events = INPUT_KEY_PRESS(key) | INPUT_KEY_RELEASE(key);
    for(uint32_t i = 0; i < output->step_count; i++) {
        input_custom_event_callback(toggle_events, instance);
    }
}

typedef void (*InputEncoderResultHandler)(
    Input* instance,
    const InputEncoderFilterOutput* output,
    uint32_t now_ms);

static void input_encoder_result_none_handler(
    Input* instance,
    const InputEncoderFilterOutput* output,
    uint32_t now_ms) {
    UNUSED(instance);
    UNUSED(output);
    UNUSED(now_ms);
}

static void input_encoder_result_emit_up_handler(
    Input* instance,
    const InputEncoderFilterOutput* output,
    uint32_t now_ms) {
    input_encoder_emit_steps(
        instance, InputKeyUp, InputEncoderDebugEventTypeEmitUp, output, now_ms);
}

static void input_encoder_result_emit_down_handler(
    Input* instance,
    const InputEncoderFilterOutput* output,
    uint32_t now_ms) {
    input_encoder_emit_steps(
        instance, InputKeyDown, InputEncoderDebugEventTypeEmitDown, output, now_ms);
}

static void input_encoder_result_drop_cancel_handler(
    Input* instance,
    const InputEncoderFilterOutput* output,
    uint32_t now_ms) {
    input_encoder_publish_debug(
        instance, InputEncoderDebugEventTypeDropCancel, output->net_steps, 0, now_ms);
}

static void input_encoder_result_drop_reverse_handler(
    Input* instance,
    const InputEncoderFilterOutput* output,
    uint32_t now_ms) {
    input_encoder_publish_debug(
        instance, InputEncoderDebugEventTypeDropReverse, output->net_steps, 0, now_ms);
}

static const InputEncoderResultHandler input_encoder_result_handlers[] = {
    [InputEncoderFilterResultNone] = input_encoder_result_none_handler,
    [InputEncoderFilterResultEmitUp] = input_encoder_result_emit_up_handler,
    [InputEncoderFilterResultEmitDown] = input_encoder_result_emit_down_handler,
    [InputEncoderFilterResultDropCancel] = input_encoder_result_drop_cancel_handler,
    [InputEncoderFilterResultDropReverse] = input_encoder_result_drop_reverse_handler,
};
static_assert(COUNT_OF(input_encoder_result_handlers) == InputEncoderFilterResultMax);

static void input_encoder_apply_output(
    Input* instance,
    const InputEncoderFilterOutput* output,
    uint32_t now_ms) {
    furi_assert(instance);
    furi_assert(output);
    furi_check(output->result < InputEncoderFilterResultMax);

    input_encoder_result_handlers[output->result](instance, output, now_ms);
}

static void input_encoder_queue_callback(FuriEventLoopObject* object, void* context) {
    furi_assert(context);
    Input* instance = context;
    furi_assert(object == instance->encoder_queue);

    int16_t delta = 0;
    if(furi_message_queue_get(instance->encoder_queue, &delta, 0) == FuriStatusOk) {
        const uint32_t now_ms = input_now_ms();
        input_encoder_publish_debug(instance, InputEncoderDebugEventTypeRaw, delta, 0, now_ms);

        const InputEncoderFilterOutput output =
            input_encoder_filter_feed(&instance->encoder_filter, delta, now_ms);

        if(output.should_start_timer) {
            const uint32_t ticks = furi_ms_to_ticks(instance->encoder_filter.config.settle_ms);
            furi_event_loop_timer_start(instance->encoder_settle_timer, ticks > 0 ? ticks : 1);
        }

        input_encoder_apply_output(instance, &output, now_ms);
    }
}

static void input_encoder_settle_timer_callback(void* context) {
    furi_assert(context);
    Input* instance = context;
    const uint32_t now_ms = input_now_ms();

    const InputEncoderFilterOutput output =
        input_encoder_filter_flush(&instance->encoder_filter, now_ms);
    input_encoder_apply_output(instance, &output, now_ms);
}

typedef void (*InputApiMessageHandler)(Input* instance, const InputApiMessage* message);

static void
    input_encoder_get_status_api_message_handler(Input* instance, const InputApiMessage* message) {
    furi_assert(instance);
    furi_assert(message);

    InputEncoderFilterStatus* out_status = message->data.encoder_get_status.out_status;
    furi_assert(out_status);

    out_status->config = instance->encoder_filter.config;
    out_status->emitted_count = instance->encoder_filter.emitted_count;
    out_status->dropped_cancel_count = instance->encoder_filter.dropped_cancel_count;
    out_status->dropped_reverse_count = instance->encoder_filter.dropped_reverse_count;
}

static void
    input_encoder_set_config_api_message_handler(Input* instance, const InputApiMessage* message) {
    furi_assert(instance);
    furi_assert(message);

    furi_event_loop_timer_stop(instance->encoder_settle_timer);
    input_encoder_filter_set_config(
        &instance->encoder_filter, message->data.encoder_set_config.config);
}

static void input_encoder_reset_defaults_api_message_handler(
    Input* instance,
    const InputApiMessage* message) {
    furi_assert(instance);
    UNUSED(message);

    furi_event_loop_timer_stop(instance->encoder_settle_timer);
    input_encoder_filter_init(&instance->encoder_filter, NULL);
}

static const InputApiMessageHandler input_api_message_handlers[] = {
    [InputApiMessageTypeEncoderGetStatus] = input_encoder_get_status_api_message_handler,
    [InputApiMessageTypeEncoderSetConfig] = input_encoder_set_config_api_message_handler,
    [InputApiMessageTypeEncoderResetDefaults] = input_encoder_reset_defaults_api_message_handler,
};
static_assert(COUNT_OF(input_api_message_handlers) == InputApiMessageTypeMax);

static void input_api_queue_callback(FuriEventLoopObject* object, void* context) {
    furi_assert(context);
    Input* instance = context;
    furi_assert(object == instance->api_queue);

    InputApiMessage message;
    if(furi_message_queue_get(instance->api_queue, &message, 0) == FuriStatusOk) {
        furi_check(message.type < InputApiMessageTypeMax);
        input_api_message_handlers[message.type](instance, &message);
        api_lock_unlock(message.api_lock);
    }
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
        if(furi_message_queue_put(input->encoder_queue, &delta, 0) != FuriStatusOk) {
            FURI_LOG_W(TAG, "Encoder queue full, dropping delta %d", (int)delta);
        }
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

    input->api_queue = furi_message_queue_alloc(INPUT_REQUEST_QUEUE_SIZE, sizeof(InputApiMessage));
    input->encoder_queue = furi_message_queue_alloc(INPUT_ENCODER_QUEUE_SIZE, sizeof(int16_t));
    input->encoder_debug_pubsub = furi_pubsub_alloc();
    input_encoder_filter_init(&input->encoder_filter, NULL);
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
        input->event_loop, input->api_queue, FuriEventLoopEventIn, input_api_queue_callback, input);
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
