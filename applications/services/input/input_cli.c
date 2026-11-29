#include <furi/furi.h>

#include <inttypes.h>
#include <input/input_i.h>
#include <containers/pipe.h>
#include <cli/args.h>
#include <cli/cli_command.h>

static void input_cli_print_usage(PipeSide* pipe, void* context) {
    UNUSED(pipe);
    UNUSED(context);

    printf("Usage: input <command>\r\n");
    printf("Commands:\r\n");
    printf("\tdump - Dumps incoming input events\r\n");
    printf("\tsend <key> <type> - Inject input\r\n");
    printf("\tenc status - Show encoder filter settings and stats\r\n");
    printf("\tenc set <settle_ms> <lockout_ms> <confirm_steps> - Tune encoder filter live\r\n");
    printf("\tenc off - Disable encoder filter (stock pass-through)\r\n");
    printf("\tenc reset - Restore default encoder filter settings and clear stats\r\n");
    printf("\tenc log - Stream raw encoder deltas and filter decisions\r\n");
}

static void input_cli_dump_events_callback(const void* value, void* ctx) {
    furi_assert(value);
    furi_assert(ctx);
    FuriMessageQueue* input_queue = ctx;
    furi_message_queue_put(input_queue, value, FuriWaitForever);
}

static void input_cli_dump(PipeSide* pipe, FuriPubSub* input_events) {
    FuriMessageQueue* input_queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    FuriPubSubSubscription* input_subscription =
        furi_pubsub_subscribe(input_events, input_cli_dump_events_callback, input_queue);

    InputEvent input_event;
    printf("Press CTRL+C to stop\r\n");
    while(!cli_is_pipe_broken_or_is_etx_next_char(pipe)) {
        if(furi_message_queue_get(input_queue, &input_event, 100) == FuriStatusOk) {
            printf(
                "key: %s type: %s\r\n",
                input_get_key_name(input_event.key),
                input_get_type_name(input_event.type));
            fflush(stdout);
        }
    }

    furi_pubsub_unsubscribe(input_events, input_subscription);
    furi_message_queue_free(input_queue);
}

static void input_cli_command_send(PipeSide* pipe, FuriString* args, FuriPubSub* input_events) {
    UNUSED(pipe);
    UNUSED(args);

    InputKey key = InputKeyUp;
    InputType type = InputTypePress;
    FuriString* str_tmp = furi_string_alloc();

    bool args_parsed = false;
    do {
        if(!args_read_string_and_trim(args, str_tmp)) break;
        size_t i = 0;
        for(i = 0; i < InputKeyMAX; i++) {
            if(furi_string_cmp_str(str_tmp, input_get_key_name(i)) == 0) break;
        }
        if(i == InputKeyMAX) break;
        key = i;

        if(!args_read_string_and_trim(args, str_tmp)) break;
        for(i = 0; i < InputTypeMAX; i++) {
            if(furi_string_cmp_str(str_tmp, input_get_type_name(i)) == 0) break;
        }
        if(i == InputTypeMAX) break;
        type = i;

        args_parsed = true;
    } while(false);

    if(!args_parsed) {
        input_cli_print_usage(pipe, NULL);
    } else {
        InputEvent event = {
            .key = key,
            .type = type,
            .sequence_source = INPUT_SEQUENCE_SOURCE_SOFTWARE,
            .sequence_number = 0,
        };
        furi_pubsub_publish(input_events, &event);
    }

    furi_string_free(str_tmp);
}

static void input_cli_enc_print_status(Input* input) {
    InputEncoderFilterStatus status;
    input_encoder_filter_get_status(input, &status);

    printf("Encoder filter:\r\n");
    printf("  settle_ms:     %" PRIu32 "\r\n", status.config.settle_ms);
    printf("  lockout_ms:    %" PRIu32 "\r\n", status.config.reversal_lockout_ms);
    printf("  confirm_steps: %u\r\n", (unsigned int)status.config.reversal_confirm_steps);
    printf("Stats:\r\n");
    printf("  emitted:         %" PRIu32 "\r\n", status.emitted_count);
    printf("  dropped_cancel:  %" PRIu32 "\r\n", status.dropped_cancel_count);
    printf("  dropped_reverse: %" PRIu32 "\r\n", status.dropped_reverse_count);
}

static void input_cli_enc_debug_callback(const void* value, void* ctx) {
    furi_assert(value);
    furi_assert(ctx);
    FuriMessageQueue* debug_queue = ctx;
    furi_message_queue_put(debug_queue, value, 0);
}

static const char* input_cli_enc_event_name(InputEncoderDebugEventType type) {
    switch(type) {
    case InputEncoderDebugEventRaw:
        return "RAW";
    case InputEncoderDebugEventEmitUp:
        return "EMIT UP";
    case InputEncoderDebugEventEmitDown:
        return "EMIT DOWN";
    case InputEncoderDebugEventDropCancel:
        return "DROP CANCEL";
    case InputEncoderDebugEventDropReverse:
        return "DROP REVERSE";
    default:
        return "UNKNOWN";
    }
}

static void input_cli_enc_log(PipeSide* pipe, Input* input) {
    FuriPubSub* debug_pubsub = input_get_encoder_debug_pubsub(input);
    FuriMessageQueue* debug_queue = furi_message_queue_alloc(32, sizeof(InputEncoderDebugEvent));
    FuriPubSubSubscription* subscription =
        furi_pubsub_subscribe(debug_pubsub, input_cli_enc_debug_callback, debug_queue);

    InputEncoderDebugEvent event;
    bool has_prev = false;
    uint32_t prev_tick_ms = 0;

    printf("Streaming encoder events. Press CTRL+C to stop\r\n");
    while(!cli_is_pipe_broken_or_is_etx_next_char(pipe)) {
        if(furi_message_queue_get(debug_queue, &event, 100) == FuriStatusOk) {
            const uint32_t dt_ms = has_prev ? (event.tick_ms - prev_tick_ms) : 0;
            has_prev = true;
            prev_tick_ms = event.tick_ms;

            printf(
                "[+%4" PRIu32 "ms] %-12s delta=%+" PRId32 "\r\n",
                dt_ms,
                input_cli_enc_event_name(event.type),
                event.delta);
            fflush(stdout);
        }
    }

    furi_pubsub_unsubscribe(debug_pubsub, subscription);
    furi_message_queue_free(debug_queue);
}

static void input_cli_command_enc(PipeSide* pipe, FuriString* args) {
    FuriString* subcmd = furi_string_alloc();
    Input* input = furi_record_open(RECORD_INPUT);

    bool handled = false;
    do {
        if(!args_read_string_and_trim(args, subcmd)) break;

        if(furi_string_cmp_str(subcmd, "status") == 0) {
            input_cli_enc_print_status(input);
            handled = true;
        } else if(furi_string_cmp_str(subcmd, "off") == 0) {
            const EncoderFilterConfig cfg = {
                .settle_ms = 0,
                .reversal_lockout_ms = 0,
                .reversal_confirm_steps = 0,
            };
            input_encoder_filter_set_config(input, &cfg);
            printf("Encoder filter disabled (stock pass-through)\r\n");
            handled = true;
        } else if(furi_string_cmp_str(subcmd, "reset") == 0) {
            input_encoder_filter_reset_defaults(input);
            input_cli_enc_print_status(input);
            handled = true;
        } else if(furi_string_cmp_str(subcmd, "log") == 0) {
            input_cli_enc_log(pipe, input);
            handled = true;
        } else if(furi_string_cmp_str(subcmd, "set") == 0) {
            int settle_ms = 0;
            int lockout_ms = 0;
            int confirm_steps = 0;

            if(!args_read_int_and_trim(args, &settle_ms) ||
               !args_read_int_and_trim(args, &lockout_ms) ||
               !args_read_int_and_trim(args, &confirm_steps)) {
                break;
            }

            if(settle_ms < 0 || (uint32_t)settle_ms > ENCODER_FILTER_MAX_SETTLE_MS ||
               lockout_ms < 0 || (uint32_t)lockout_ms > ENCODER_FILTER_MAX_REVERSAL_LOCKOUT_MS ||
               confirm_steps < 0 ||
               (uint32_t)confirm_steps > ENCODER_FILTER_MAX_REVERSAL_CONFIRM_STEPS) {
                printf(
                    "Out of range: settle_ms 0..%u, lockout_ms 0..%u, confirm_steps 0..%u\r\n",
                    ENCODER_FILTER_MAX_SETTLE_MS,
                    ENCODER_FILTER_MAX_REVERSAL_LOCKOUT_MS,
                    ENCODER_FILTER_MAX_REVERSAL_CONFIRM_STEPS);
                handled = true;
                break;
            }

            const EncoderFilterConfig cfg = {
                .settle_ms = (uint32_t)settle_ms,
                .reversal_lockout_ms = (uint32_t)lockout_ms,
                .reversal_confirm_steps = (uint8_t)confirm_steps,
            };
            input_encoder_filter_set_config(input, &cfg);
            input_cli_enc_print_status(input);
            handled = true;
        }
    } while(false);

    if(!handled) {
        input_cli_print_usage(pipe, NULL);
    }

    furi_record_close(RECORD_INPUT);
    furi_string_free(subcmd);
}

void input_cli_command(PipeSide* pipe, FuriString* args, void* context) {
    UNUSED(context);

    FuriString* cmd = furi_string_alloc();
    FuriPubSub* input_events = furi_record_open(RECORD_INPUT_EVENTS);

    bool cmd_parsed = false;
    do {
        if(!args_read_string_and_trim(args, cmd)) break;
        if(furi_string_cmp_str(cmd, "dump") == 0) {
            input_cli_dump(pipe, input_events);
        } else if(furi_string_cmp_str(cmd, "send") == 0) {
            input_cli_command_send(pipe, args, input_events);
        } else if(furi_string_cmp_str(cmd, "enc") == 0) {
            input_cli_command_enc(pipe, args);
        } else {
            break;
        }

        cmd_parsed = true;
    } while(false);

    if(!cmd_parsed) {
        input_cli_print_usage(pipe, NULL);
    }

    furi_string_free(cmd);
    furi_record_close(RECORD_INPUT_EVENTS);
}
