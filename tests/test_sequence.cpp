#include "test_framework.hpp"

#include "rail50159/sequence_window.hpp"
#include "rail50159/time.hpp"

using namespace rail50159;

R50159_TEST(sequence_window_accepts_in_order_and_replays) {
    SequenceWindow window(64);
    for (std::uint32_t sequence = 0; sequence < 8U; ++sequence) {
        const auto check = window.checkAndMark(sequence);
        R50159_CHECK_EQ(check.code, ErrorCode::Ok);
        R50159_CHECK(check.newly_accepted);
    }
    R50159_CHECK_EQ(window.nextExpected(), 8ULL);

    const auto replay = window.checkAndMark(3U);
    R50159_CHECK_EQ(replay.code, ErrorCode::SequenceReplay);
}

R50159_TEST(sequence_window_blocks_out_of_order_duplicates_then_delivers_gap) {
    SequenceWindow window(64);

    R50159_CHECK_EQ(window.checkAndMark(2U).code, ErrorCode::Ok);
    R50159_CHECK_EQ(window.checkAndMark(1U).code, ErrorCode::Ok);

    const auto duplicate = window.checkAndMark(2U);
    R50159_CHECK_EQ(duplicate.code, ErrorCode::SequenceDuplicate);

    const auto gap = window.checkAndMark(0U);
    R50159_CHECK_EQ(gap.code, ErrorCode::Ok);
    R50159_CHECK(gap.advanced);
    R50159_CHECK_EQ(window.nextExpected(), 3ULL);

    R50159_CHECK_EQ(window.checkAndMark(0U).code, ErrorCode::SequenceReplay);
    R50159_CHECK_EQ(window.checkAndMark(3U).code, ErrorCode::Ok);
    R50159_CHECK_EQ(window.nextExpected(), 4ULL);
}

R50159_TEST(sequence_window_handles_wrap_and_blocks_wrapped_reuse) {
    SequenceWindow window(64, 0xFFFFFFFEULL);

    R50159_CHECK_EQ(window.checkAndMark(0xFFFFFFFEU).code, ErrorCode::Ok);
    R50159_CHECK_EQ(window.checkAndMark(0xFFFFFFFFU).code, ErrorCode::Ok);
    const auto wrap = window.checkAndMark(0U);
    R50159_CHECK_EQ(wrap.code, ErrorCode::Ok);
    R50159_CHECK_EQ(wrap.extended_sequence, (1ULL << 32));
    R50159_CHECK_EQ(window.nextExpected(), (1ULL << 32) + 1);

    // The old 0xFFFFFFFF wire value now belongs to the previous wrap epoch.
    R50159_CHECK_EQ(window.checkAndMark(0xFFFFFFFFU).code, ErrorCode::SequenceReplay);
    // Reusing wire sequence 0 after it has been consumed is also blocked.
    R50159_CHECK_EQ(window.checkAndMark(0U).code, ErrorCode::SequenceReplay);
    R50159_CHECK_EQ(window.checkAndMark(1U).code, ErrorCode::Ok);
}

R50159_TEST(sequence_window_rejects_future_beyond_window) {
    SequenceWindow window(4);
    R50159_CHECK_EQ(window.checkAndMark(4U).code, ErrorCode::SequenceWindowOverflow);
    R50159_CHECK_EQ(window.checkAndMark(0U).code, ErrorCode::Ok);
    R50159_CHECK_EQ(window.nextExpected(), 1ULL);
}

R50159_TEST(timing_guard_enforces_age_and_round_trip_threshold) {
    TimingGuard guard(TimingPolicy{1000U, 0U});
    std::unordered_map<std::uint64_t, std::uint32_t> sent{{100U, 7U}};

    const TimingDecision good = guard.evaluate(600U, 500U, 100U, sent);
    R50159_CHECK_EQ(good.code, ErrorCode::Ok);
    R50159_CHECK_EQ(good.round_trip_us, 500ULL);

    const TimingDecision late_rtt = guard.evaluate(2000U, 1500U, 100U, sent);
    R50159_CHECK_EQ(late_rtt.code, ErrorCode::RttExceeded);

    const TimingDecision stale = guard.evaluate(2000U, 0U, 0U, sent);
    R50159_CHECK_EQ(stale.code, ErrorCode::TimestampExpired);

    const TimingDecision unknown_echo = guard.evaluate(10U, 0U, 123U, sent);
    R50159_CHECK_EQ(unknown_echo.code, ErrorCode::EchoTimestampUnknown);

    const TimingDecision future = guard.evaluate(10U, 999U, 0U, sent);
    R50159_CHECK_EQ(future.code, ErrorCode::FutureTimestamp);
}
