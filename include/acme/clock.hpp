#pragma once

#include <chrono>
#include <cstdint>

namespace acme {

// Injectable clock so expiry/TTL logic is deterministic in unit tests.
class Clock {
public:
  virtual ~Clock() = default;
  virtual int64_t nowSeconds() const = 0;
};

class SystemClock final : public Clock {
public:
  int64_t nowSeconds() const override {
    return static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
  }
};

// Mutable clock for tests: starts at `epochSeconds` and advances explicitly.
class FakeClock final : public Clock {
public:
  explicit FakeClock(int64_t epochSeconds = 1'700'000'000) : now_(epochSeconds) {}

  int64_t nowSeconds() const override { return now_; }
  void set(int64_t seconds) { now_ = seconds; }
  void advance(int64_t seconds) { now_ += seconds; }

private:
  int64_t now_;
};

}  // namespace acme
