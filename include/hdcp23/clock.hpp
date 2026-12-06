#pragma once

#include <chrono>
#include <cstdint>

namespace hdcp23 {

class Clock {
public:
    virtual ~Clock() = default;
    virtual std::int64_t now_millis() const = 0;
};

class SystemClock final : public Clock {
public:
    std::int64_t now_millis() const override {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    }
};

class MockClock final : public Clock {
public:
    explicit MockClock(std::int64_t initial_millis = 0) : now_millis_(initial_millis) {}

    std::int64_t now_millis() const override { return now_millis_; }

    void set(std::int64_t value) { now_millis_ = value; }
    void advance(std::int64_t delta_millis) { now_millis_ += delta_millis; }

private:
    std::int64_t now_millis_;
};

}  // namespace hdcp23
