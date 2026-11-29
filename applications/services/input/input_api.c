#include "input_i.h"

static void input_send_api_message(Input* instance, InputApiMessage* message) {
    furi_assert(instance);
    furi_assert(message);

    message->api_lock = api_lock_alloc_locked();
    furi_check(
        furi_message_queue_put(instance->api_queue, message, FuriWaitForever) == FuriStatusOk);
    api_lock_wait_unlock_and_free(message->api_lock);
}

void input_get_encoder_filter_status(Input* instance, InputEncoderFilterStatus* out_status) {
    furi_check(instance);
    furi_check(out_status);

    InputApiMessage message = {
        .type = InputApiMessageTypeEncoderGetStatus,
        .data.encoder_get_status =
            {
                .out_status = out_status,
            },
    };
    input_send_api_message(instance, &message);
}

void input_set_encoder_filter_config(Input* instance, const InputEncoderFilterConfig* config) {
    furi_check(instance);
    furi_check(config);

    InputApiMessage message = {
        .type = InputApiMessageTypeEncoderSetConfig,
        .data.encoder_set_config =
            {
                .config = config,
            },
    };
    input_send_api_message(instance, &message);
}

void input_reset_encoder_filter_defaults(Input* instance) {
    furi_check(instance);

    InputApiMessage message = {
        .type = InputApiMessageTypeEncoderResetDefaults,
    };
    input_send_api_message(instance, &message);
}

FuriPubSub* input_get_encoder_debug_pubsub(const Input* instance) {
    furi_check(instance);
    return instance->encoder_debug_pubsub;
}
