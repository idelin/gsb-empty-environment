#pragma once

#include <cstdint>
#include <memory>
#include <unordered_map>

#include "rail50159/common.hpp"

namespace rail50159 {

class Clock {
public:
    virtual ~Clock() = default;
    virtual std::uint64_t nowMicroseconds() const = 0;
};

class SteadyClock : public Clock {
public:
    std::uint64_t nowMicroseconds() const override;
};

class FakeClock : public Clock {
public:
    explicit FakeClock(std::uint64_t initial_microseconds = 0)
        : now_(initial_microseconds) {}

    std::uint64_t nowMicroseconds() const override { return now_; }
    void advance(std::uint64_t delta_microseconds) { now_ += delta_microseconds; }
    void set(std::uint64_t value) { now_ = value; }

private:
    std::uint64_t now_;
};

class NonceSource {
public:
    virtual ~NonceSource() = default;
    virtual std::uint64_t next() = 0;
};

class SystemNonceSource : public NonceSource {
public:
    std::uint64_t next() override;
};

class CounterNonceSource : public NonceSource {
public:
    explicit CounterNonceSource(std::uint64_t initial = 1) : next_value_(initial) {}
    std::uint64_t next() override { return next_value_++; }

private:
    std::uint64_t next_value_;
};

struct TimingPolicy {
    std::uint64_t t_max_us = 5'000'000U;
    std::uint64_t clock_skew_us = 100'000U;
};

struct TimingDecision {
    ErrorCode code = ErrorCode::Ok;
    std::uint64_t round_trip_us = 0;
};

// Evaluates both the originator timestamp age and the echoed round-trip.
// echoed_timestamps maps a locally issued timestamp to the sequence/control
// identifier that carried it.
class TimingGuard {
public:
    explicit TimingGuard(TimingPolicy policy = {});

    TimingDecision evaluate(
        std::uint64_t now_us,
        std::uint64_t frame_local_timestamp_us,
        std::uint64_t echo_timestamp_us,
        const std::unordered_map<std::uint64_t, std::uint32_t>& echoed_timestamps) const;

private:
    TimingPolicy policy_;
};

}  // namespace rail50159
