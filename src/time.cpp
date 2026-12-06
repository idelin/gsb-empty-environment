#include "rail50159/time.hpp"

#include <chrono>
#include <random>

namespace rail50159 {

std::uint64_t SteadyClock::nowMicroseconds() const {
    const auto duration = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(duration).count());
}

std::uint64_t SystemNonceSource::next() {
    std::uint64_t value = 0;
    std::random_device device;
    for (int block = 0; block < 2; ++block) {
        value = (value << 32) | static_cast<std::uint32_t>(device());
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    value ^= static_cast<std::uint64_t>(now);
    return value == 0 ? 0x9E3779B97F4A7C15ULL : value;
}

TimingGuard::TimingGuard(TimingPolicy policy) : policy_(policy) {}

TimingDecision TimingGuard::evaluate(
    std::uint64_t now_us,
    std::uint64_t frame_local_timestamp_us,
    std::uint64_t echo_timestamp_us,
    const std::unordered_map<std::uint64_t, std::uint32_t>& echoed_timestamps) const {
    TimingDecision decision;

    if (frame_local_timestamp_us > now_us &&
        frame_local_timestamp_us - now_us > policy_.clock_skew_us) {
        decision.code = ErrorCode::FutureTimestamp;
        return decision;
    }

    const std::uint64_t frame_age_us =
        now_us >= frame_local_timestamp_us ? now_us - frame_local_timestamp_us : 0U;
    if (frame_age_us > policy_.t_max_us) {
        decision.code = ErrorCode::TimestampExpired;
        return decision;
    }

    if (echo_timestamp_us != 0U) {
        if (echoed_timestamps.find(echo_timestamp_us) == echoed_timestamps.end()) {
            decision.code = ErrorCode::EchoTimestampUnknown;
            return decision;
        }

        if (now_us < echo_timestamp_us) {
            if (echo_timestamp_us - now_us > policy_.clock_skew_us) {
                decision.code = ErrorCode::FutureTimestamp;
                return decision;
            }
            decision.round_trip_us = 0;
        } else {
            decision.round_trip_us = now_us - echo_timestamp_us;
        }

        if (decision.round_trip_us > policy_.t_max_us) {
            decision.code = ErrorCode::RttExceeded;
            return decision;
        }
    }

    return decision;
}

}  // namespace rail50159
