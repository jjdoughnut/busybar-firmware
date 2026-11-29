#include "../unit_tests.h"
#include <input/input_encoder_filter.h>

#define INPUT_ENCODER_FILTER_TEST_QEI_PERIOD_MS (10U)

typedef struct {
    uint32_t up_count;
    uint32_t down_count;
} InputEncoderFilterTestCounts;

static void input_encoder_filter_test_record(
    InputEncoderFilterTestCounts* counts,
    const InputEncoderFilterOutput* output) {
    if(output->result == InputEncoderFilterResultEmitUp) {
        counts->up_count += output->step_count;
    } else if(output->result == InputEncoderFilterResultEmitDown) {
        counts->down_count += output->step_count;
    }
}

static InputEncoderFilterTestCounts input_encoder_filter_test_run_qei_stream(
    InputEncoderFilter* instance,
    const int16_t* deltas,
    size_t delta_count,
    uint32_t start_ms) {
    InputEncoderFilterTestCounts counts = {0};
    bool is_timer_armed = false;
    uint32_t timer_fire_ms = 0;

    for(size_t i = 0; i < delta_count; i++) {
        const uint32_t now_ms = start_ms + ((uint32_t)i * INPUT_ENCODER_FILTER_TEST_QEI_PERIOD_MS);

        if(is_timer_armed && now_ms >= timer_fire_ms) {
            is_timer_armed = false;
            const InputEncoderFilterOutput flush_out =
                input_encoder_filter_flush(instance, timer_fire_ms);
            input_encoder_filter_test_record(&counts, &flush_out);
        }

        const InputEncoderFilterOutput feed_out =
            input_encoder_filter_feed(instance, deltas[i], now_ms);
        input_encoder_filter_test_record(&counts, &feed_out);

        if(feed_out.should_start_timer) {
            is_timer_armed = true;
            timer_fire_ms = now_ms + instance->config.settle_ms;
        }
    }

    if(is_timer_armed) {
        const InputEncoderFilterOutput flush_out =
            input_encoder_filter_flush(instance, timer_fire_ms);
        input_encoder_filter_test_record(&counts, &flush_out);
    }

    return counts;
}

MU_TEST(input_encoder_filter_test_fast_spin_preserves_all_steps) {
    InputEncoderFilter filter;
    input_encoder_filter_init(&filter, NULL);

    int16_t deltas[20];
    for(size_t i = 0; i < COUNT_OF(deltas); i++) {
        deltas[i] = 1;
    }

    const InputEncoderFilterTestCounts counts =
        input_encoder_filter_test_run_qei_stream(&filter, deltas, COUNT_OF(deltas), 1000U);

    mu_assert_int_eq(20, (int)counts.up_count);
    mu_assert_int_eq(0, (int)counts.down_count);
    mu_assert_int_eq(20, (int)filter.emitted_count);
    mu_assert_int_eq(0, (int)filter.dropped_cancel_count);
    mu_assert_int_eq(0, (int)filter.dropped_reverse_count);
}

MU_TEST(input_encoder_filter_test_quick_reversal) {
    InputEncoderFilter filter;
    input_encoder_filter_init(&filter, NULL);

    const int16_t deltas[] = {1, 1, 1, -1, -1, -1, -1, -1, -1};
    const InputEncoderFilterTestCounts counts =
        input_encoder_filter_test_run_qei_stream(&filter, deltas, COUNT_OF(deltas), 1000U);

    mu_assert_int_eq(3, (int)counts.up_count);
    mu_assert_int_eq(5, (int)counts.down_count);
    mu_assert_int_eq(1, (int)filter.dropped_reverse_count);
}

MU_TEST(input_encoder_filter_test_bouncy_sequence_and_cancel) {
    InputEncoderFilter filter;
    input_encoder_filter_init(&filter, NULL);

    const int16_t bouncy[] = {1, -1, 1, 1, -1, 1};
    const InputEncoderFilterTestCounts counts =
        input_encoder_filter_test_run_qei_stream(&filter, bouncy, COUNT_OF(bouncy), 1000U);

    mu_assert_int_eq(2, (int)counts.up_count);
    mu_assert_int_eq(0, (int)counts.down_count);

    // Net-zero single-window bounce cancels cleanly
    const InputEncoderFilterOutput feed_a = input_encoder_filter_feed(&filter, 1, 2000U);
    mu_assert(feed_a.should_start_timer, "expected settle timer to start");
    const InputEncoderFilterOutput feed_b = input_encoder_filter_feed(&filter, -1, 2010U);
    mu_assert(!feed_b.should_start_timer, "timer should already be active");

    const InputEncoderFilterOutput cancel_out = input_encoder_filter_flush(&filter, 2030U);
    mu_assert_int_eq(InputEncoderFilterResultDropCancel, (int)cancel_out.result);
    mu_assert_int_eq(0, (int)cancel_out.step_count);
    mu_assert_int_eq(1, (int)filter.dropped_cancel_count);

    // Flushing when no settle window is active is a safe no-op
    const InputEncoderFilterOutput stale_out = input_encoder_filter_flush(&filter, 2040U);
    mu_assert_int_eq(InputEncoderFilterResultNone, (int)stale_out.result);
    mu_assert_int_eq(0, (int)stale_out.step_count);
}

MU_TEST(input_encoder_filter_test_reversal_guard_and_pause) {
    InputEncoderFilter filter;
    input_encoder_filter_init(&filter, NULL);

    // Establish forward direction at t=1030ms
    input_encoder_filter_feed(&filter, 1, 1000U);
    const InputEncoderFilterOutput first = input_encoder_filter_flush(&filter, 1030U);
    mu_assert_int_eq(InputEncoderFilterResultEmitUp, (int)first.result);
    mu_assert_int_eq(1, (int)first.step_count);

    // Isolated reverse glitch within lockout is dropped
    input_encoder_filter_feed(&filter, -1, 1070U);
    const InputEncoderFilterOutput glitch_a = input_encoder_filter_flush(&filter, 1100U);
    mu_assert_int_eq(InputEncoderFilterResultDropReverse, (int)glitch_a.result);
    mu_assert_int_eq(1, (int)filter.reverse_streak);

    // Subsequent forward step resets reverse_streak
    input_encoder_filter_feed(&filter, 1, 1130U);
    const InputEncoderFilterOutput fwd = input_encoder_filter_flush(&filter, 1160U);
    mu_assert_int_eq(InputEncoderFilterResultEmitUp, (int)fwd.result);
    mu_assert_int_eq(0, (int)filter.reverse_streak);

    // Another isolated reverse glitch is still dropped
    input_encoder_filter_feed(&filter, -1, 1190U);
    const InputEncoderFilterOutput glitch_b = input_encoder_filter_flush(&filter, 1220U);
    mu_assert_int_eq(InputEncoderFilterResultDropReverse, (int)glitch_b.result);

    // After pausing >= 200ms since last emit (1160 + 200 = 1360), first reverse step emits
    input_encoder_filter_feed(&filter, -1, 1340U);
    const InputEncoderFilterOutput post_pause = input_encoder_filter_flush(&filter, 1370U);
    mu_assert_int_eq(InputEncoderFilterResultEmitDown, (int)post_pause.result);
    mu_assert_int_eq(1, (int)post_pause.step_count);
}

MU_TEST(input_encoder_filter_test_strict_lockout_and_wraparound) {
    InputEncoderFilter filter;
    const InputEncoderFilterConfig strict_config = {
        .settle_ms = 0U,
        .reversal_lockout_ms = 200U,
        .reversal_confirm_steps = 0U,
    };
    input_encoder_filter_init(&filter, &strict_config);

    const InputEncoderFilterOutput up = input_encoder_filter_feed(&filter, 1, 1000U);
    mu_assert_int_eq(InputEncoderFilterResultEmitUp, (int)up.result);
    mu_assert(!up.should_start_timer, "settle_ms=0 must not arm timer");

    mu_assert_int_eq(
        InputEncoderFilterResultDropReverse,
        (int)input_encoder_filter_feed(&filter, -1, 1050U).result);
    mu_assert_int_eq(
        InputEncoderFilterResultDropReverse,
        (int)input_encoder_filter_feed(&filter, -1, 1100U).result);
    mu_assert_int_eq(
        InputEncoderFilterResultDropReverse,
        (int)input_encoder_filter_feed(&filter, -1, 1199U).result);

    const InputEncoderFilterOutput after_lockout = input_encoder_filter_feed(&filter, -1, 1200U);
    mu_assert_int_eq(InputEncoderFilterResultEmitDown, (int)after_lockout.result);

    // 32-bit tick wraparound check
    input_encoder_filter_set_config(&filter, &strict_config);
    mu_assert_int_eq(
        InputEncoderFilterResultEmitUp,
        (int)input_encoder_filter_feed(&filter, 1, 0xFFFFFF9CU).result);
    mu_assert_int_eq(
        InputEncoderFilterResultDropReverse,
        (int)input_encoder_filter_feed(&filter, -1, 0x00000032U).result);
    mu_assert_int_eq(
        InputEncoderFilterResultEmitDown,
        (int)input_encoder_filter_feed(&filter, -1, 0x00000064U).result);
}

MU_TEST(input_encoder_filter_test_passthrough_and_zero_delta) {
    InputEncoderFilter filter;
    const InputEncoderFilterConfig off_config = {
        .settle_ms = 0U,
        .reversal_lockout_ms = 0U,
        .reversal_confirm_steps = 0U,
    };
    input_encoder_filter_init(&filter, &off_config);

    mu_assert_int_eq(
        InputEncoderFilterResultNone, (int)input_encoder_filter_feed(&filter, 0, 10U).result);
    mu_assert_int_eq(
        InputEncoderFilterResultEmitUp, (int)input_encoder_filter_feed(&filter, 2, 10U).result);
    mu_assert_int_eq(
        InputEncoderFilterResultEmitDown, (int)input_encoder_filter_feed(&filter, -3, 10U).result);
    mu_assert_int_eq(
        InputEncoderFilterResultEmitUp, (int)input_encoder_filter_feed(&filter, 1, 10U).result);
}

MU_TEST_SUITE(input_encoder_filter_test_suite) {
    MU_RUN_TEST(input_encoder_filter_test_fast_spin_preserves_all_steps);
    MU_RUN_TEST(input_encoder_filter_test_quick_reversal);
    MU_RUN_TEST(input_encoder_filter_test_bouncy_sequence_and_cancel);
    MU_RUN_TEST(input_encoder_filter_test_reversal_guard_and_pause);
    MU_RUN_TEST(input_encoder_filter_test_strict_lockout_and_wraparound);
    MU_RUN_TEST(input_encoder_filter_test_passthrough_and_zero_delta);
}

int run_minunit_input_encoder_filter_test(void) {
    MU_RUN_SUITE(input_encoder_filter_test_suite);
    return MU_EXIT_CODE;
}
