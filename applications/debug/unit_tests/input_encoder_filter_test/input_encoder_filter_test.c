#include "../unit_tests.h"
#include <input/input_encoder_filter.h>

typedef struct {
    uint32_t dt_ms;
    int16_t delta;
} InputEncoderFilterTestPacket;

typedef struct {
    uint32_t up_count;
    uint32_t down_count;
    char sequence[32];
    size_t sequence_len;
} InputEncoderFilterTestTrace;

static void input_encoder_filter_test_record(
    InputEncoderFilterTestTrace* trace,
    const InputEncoderFilterOutput* output) {
    if(output->result == InputEncoderFilterResultEmitUp) {
        trace->up_count += output->step_count;
        for(uint32_t i = 0U; i < output->step_count; i++) {
            if(trace->sequence_len + 1U < sizeof(trace->sequence)) {
                trace->sequence[trace->sequence_len++] = 'U';
                trace->sequence[trace->sequence_len] = '\0';
            }
        }
    } else if(output->result == InputEncoderFilterResultEmitDown) {
        trace->down_count += output->step_count;
        for(uint32_t i = 0U; i < output->step_count; i++) {
            if(trace->sequence_len + 1U < sizeof(trace->sequence)) {
                trace->sequence[trace->sequence_len++] = 'D';
                trace->sequence[trace->sequence_len] = '\0';
            }
        }
    }
}

static InputEncoderFilterTestTrace input_encoder_filter_test_replay(
    InputEncoderFilter* instance,
    const InputEncoderFilterTestPacket* packets,
    size_t packet_count,
    uint32_t start_ms) {
    InputEncoderFilterTestTrace trace = {0};
    bool is_timer_armed = false;
    uint32_t timer_fire_ms = 0U;
    uint32_t now_ms = start_ms;

    for(size_t i = 0U; i < packet_count; i++) {
        now_ms += packets[i].dt_ms;

        while(is_timer_armed && (int32_t)(now_ms - timer_fire_ms) >= 0) {
            const uint32_t fire_ms = timer_fire_ms;
            is_timer_armed = false;

            const InputEncoderFilterOutput flush_out =
                input_encoder_filter_flush(instance, fire_ms);
            input_encoder_filter_test_record(&trace, &flush_out);

            if(flush_out.should_update_timer && flush_out.timer_ms > 0U) {
                is_timer_armed = true;
                timer_fire_ms = fire_ms + flush_out.timer_ms;
            }
        }

        const InputEncoderFilterOutput feed_out =
            input_encoder_filter_feed(instance, packets[i].delta, now_ms);
        input_encoder_filter_test_record(&trace, &feed_out);

        if(feed_out.should_update_timer) {
            if(feed_out.timer_ms > 0U) {
                is_timer_armed = true;
                timer_fire_ms = now_ms + feed_out.timer_ms;
            } else {
                is_timer_armed = false;
            }
        }
    }

    while(is_timer_armed) {
        const uint32_t fire_ms = timer_fire_ms;
        is_timer_armed = false;

        const InputEncoderFilterOutput flush_out = input_encoder_filter_flush(instance, fire_ms);
        input_encoder_filter_test_record(&trace, &flush_out);

        if(flush_out.should_update_timer && flush_out.timer_ms > 0U) {
            is_timer_armed = true;
            timer_fire_ms = fire_ms + flush_out.timer_ms;
        }
    }

    return trace;
}

MU_TEST(input_encoder_filter_test_post_ipa_five_up_five_down) {
    InputEncoderFilter filter;
    input_encoder_filter_init(&filter, NULL);

    // Real 5-forward + 5-backward capture including a 139 ms trailing chatter gap on click 3
    const InputEncoderFilterTestPacket packets[] = {
        {0U, 1},     {1305U, 1}, {1432U, 1}, {139U, -1},  {28U, -9},   {29U, -12},  {1418U, 1},
        {1418U, 1},  {28U, -14}, {29U, -48}, {28U, -26},  {1703U, -1}, {28U, -23},  {29U, -1},
        {1365U, -1}, {38U, -1},  {28U, -3},  {1321U, -1}, {1230U, -1}, {1353U, -1},
    };

    const InputEncoderFilterTestTrace trace =
        input_encoder_filter_test_replay(&filter, packets, COUNT_OF(packets), 1000U);

    mu_assert_int_eq(5, (int)trace.up_count);
    mu_assert_int_eq(5, (int)trace.down_count);
    mu_assert_string_eq("UUUUUDDDDD", trace.sequence);
    mu_assert_int_eq(10, (int)filter.emitted_count);
}

MU_TEST(input_encoder_filter_test_forward_nine_clicks_with_exit_and_momentum) {
    InputEncoderFilter filter;
    input_encoder_filter_init(&filter, NULL);

    // Real 9-click forward capture with a 144 ms trailing +1 exit edge (click 4),
    // a -100/-9 chatter burst within momentum (click 6), and a 228 ms burst (click 7)
    const InputEncoderFilterTestPacket packets[] = {
        {0U, 1},    {1136U, 1}, {1006U, 1},   {141U, 1},  {979U, -1}, {28U, -17}, {144U, 1},
        {2155U, 1}, {56U, -8},  {983U, -100}, {29U, -9},  {1214U, 1}, {85U, -10}, {114U, -1},
        {29U, -5},  {899U, 1},  {1053U, 1},   {100U, -1}, {33U, -49},
    };

    const InputEncoderFilterTestTrace trace =
        input_encoder_filter_test_replay(&filter, packets, COUNT_OF(packets), 1000U);

    mu_assert_int_eq(9, (int)trace.up_count);
    mu_assert_int_eq(0, (int)trace.down_count);
    mu_assert_string_eq("UUUUUUUUU", trace.sequence);
}

MU_TEST(input_encoder_filter_test_clean_alternating_clicks) {
    InputEncoderFilter filter;
    input_encoder_filter_init(&filter, NULL);

    // Real 17-click alternating +1/-1 capture: clean -1 must reverse immediately without momentum
    const InputEncoderFilterTestPacket packets[] = {
        {0U, 1},
        {493U, -1},
        {518U, 1},
        {496U, -1},
        {423U, 1},
        {485U, -1},
        {452U, 1},
        {594U, -1},
        {422U, 1},
        {522U, -1},
        {419U, 1},
        {539U, -1},
        {429U, 1},
        {568U, -1},
        {384U, 1},
        {580U, -1},
        {388U, 1},
    };

    const InputEncoderFilterTestTrace trace =
        input_encoder_filter_test_replay(&filter, packets, COUNT_OF(packets), 1000U);

    mu_assert_int_eq(9, (int)trace.up_count);
    mu_assert_int_eq(8, (int)trace.down_count);
    mu_assert_string_eq("UDUDUDUDUDUDUDUDU", trace.sequence);
    mu_assert_int_eq(0, (int)filter.dropped_chatter_count);
}

MU_TEST(input_encoder_filter_test_continuous_forward_spin_repeat) {
    InputEncoderFilter filter;
    input_encoder_filter_init(&filter, NULL);

    // Real 540 ms continuous forward spin buried in heavy negative chatter
    const InputEncoderFilterTestPacket packets[] = {
        {0U, 1},
        {29U, -1},
        {28U, -47},
        {28U, -31},
        {29U, -2},
        {28U, -14},
        {31U, 1},
        {26U, -13},
        {28U, 1},
        {29U, 1},
        {28U, 1},
        {29U, -7},
        {28U, -9},
        {31U, -9},
        {54U, -60},
        {29U, -56},
        {57U, -16},
        {28U, -15},
    };

    const InputEncoderFilterTestTrace trace =
        input_encoder_filter_test_replay(&filter, packets, COUNT_OF(packets), 1000U);

    mu_assert_int_eq(3, (int)trace.up_count);
    mu_assert_int_eq(0, (int)trace.down_count);
    mu_assert_string_eq("UUU", trace.sequence);
}

MU_TEST(input_encoder_filter_test_mid_burst_positive_bounce_and_momentum_cap) {
    InputEncoderFilter filter;
    input_encoder_filter_init(&filter, NULL);

    // Backward bursts with mid-burst +1 followed by -1 must still resolve as DOWN
    const InputEncoderFilterTestPacket backward_bounces[] = {
        {0U, -1},
        {28U, 1},
        {28U, -1},
        {600U, -1},
        {28U, -28},
        {28U, -97},
        {28U, 1},
        {28U, -1},
    };

    const InputEncoderFilterTestTrace back_trace = input_encoder_filter_test_replay(
        &filter, backward_bounces, COUNT_OF(backward_bounces), 1000U);
    mu_assert_int_eq(0, (int)back_trace.up_count);
    mu_assert_int_eq(2, (int)back_trace.down_count);
    mu_assert_string_eq("DD", back_trace.sequence);

    // Momentum rescues at most ONE consecutive heavy-chatter burst; the 2nd flips to DOWN
    input_encoder_filter_init(&filter, NULL);
    const InputEncoderFilterTestPacket momentum_cap[] = {
        {0U, 1},
        {400U, -1},
        {28U, -25},
        {400U, -1},
        {28U, -25},
    };
    const InputEncoderFilterTestTrace mom_trace =
        input_encoder_filter_test_replay(&filter, momentum_cap, COUNT_OF(momentum_cap), 1000U);
    mu_assert_int_eq(2, (int)mom_trace.up_count);
    mu_assert_int_eq(1, (int)mom_trace.down_count);
    mu_assert_string_eq("UUD", mom_trace.sequence);
}

MU_TEST(input_encoder_filter_test_wraparound_passthrough_and_zero_delta) {
    InputEncoderFilter filter;
    input_encoder_filter_init(&filter, NULL);

    // Zero delta is ignored without touching timer state
    const InputEncoderFilterOutput zero_out = input_encoder_filter_feed(&filter, 0, 100U);
    mu_assert_int_eq(InputEncoderFilterResultNone, (int)zero_out.result);
    mu_assert(!zero_out.should_update_timer, "zero delta must not update timer");

    // Stale flush when idle is a safe no-op
    const InputEncoderFilterOutput stale_out = input_encoder_filter_flush(&filter, 200U);
    mu_assert_int_eq(InputEncoderFilterResultNone, (int)stale_out.result);

    // 32-bit tick wraparound across burst quiet window
    const InputEncoderFilterOutput wrap_start = input_encoder_filter_feed(&filter, 1, 0xFFFFFF9CU);
    mu_assert_int_eq(InputEncoderFilterResultEmitUp, (int)wrap_start.result);
    mu_assert(wrap_start.should_update_timer, "positive entry must arm idle timer");
    mu_assert_int_eq((int)INPUT_ENCODER_FILTER_DEFAULT_IDLE_MS, (int)wrap_start.timer_ms);

    const InputEncoderFilterOutput wrap_chatter =
        input_encoder_filter_feed(&filter, -40, 0x00000010U);
    mu_assert_int_eq(InputEncoderFilterResultDropChatter, (int)wrap_chatter.result);

    const InputEncoderFilterOutput wrap_end = input_encoder_filter_flush(&filter, 0x000000D8U);
    mu_assert_int_eq(InputEncoderFilterResultNone, (int)wrap_end.result);

    // Stock pass-through mode (idle_ms == 0)
    const InputEncoderFilterConfig off_config = {
        .idle_ms = 0U,
        .repeat_ms = 0U,
        .momentum_ms = 0U,
    };
    input_encoder_filter_set_config(&filter, &off_config);

    const InputEncoderFilterOutput raw_up = input_encoder_filter_feed(&filter, 2, 10U);
    mu_assert_int_eq(InputEncoderFilterResultEmitUp, (int)raw_up.result);
    mu_assert_int_eq(0, (int)raw_up.timer_ms);

    const InputEncoderFilterOutput raw_down = input_encoder_filter_feed(&filter, -30, 10U);
    mu_assert_int_eq(InputEncoderFilterResultEmitDown, (int)raw_down.result);
    mu_assert_int_eq(0, (int)raw_down.timer_ms);
}

MU_TEST_SUITE(input_encoder_filter_test_suite) {
    MU_RUN_TEST(input_encoder_filter_test_post_ipa_five_up_five_down);
    MU_RUN_TEST(input_encoder_filter_test_forward_nine_clicks_with_exit_and_momentum);
    MU_RUN_TEST(input_encoder_filter_test_clean_alternating_clicks);
    MU_RUN_TEST(input_encoder_filter_test_continuous_forward_spin_repeat);
    MU_RUN_TEST(input_encoder_filter_test_mid_burst_positive_bounce_and_momentum_cap);
    MU_RUN_TEST(input_encoder_filter_test_wraparound_passthrough_and_zero_delta);
}

int run_minunit_input_encoder_filter_test(void) {
    MU_RUN_SUITE(input_encoder_filter_test_suite);
    return MU_EXIT_CODE;
}
