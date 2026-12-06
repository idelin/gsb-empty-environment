#pragma once

#include <cstdint>

namespace hdcp23 {

class LcCircuitBreaker {
public:
    static constexpr std::uint32_t kFailureLimit = 1024;

    std::uint32_t failure_count() const noexcept { return failure_count_; }
    bool open() const noexcept { return open_; }

    // Returns true when this failure opens the circuit.
    bool record_failure() noexcept {
        if (open_) {
            return true;
        }
        ++failure_count_;
        if (failure_count_ >= kFailureLimit) {
            open_ = true;
            return true;
        }
        return false;
    }

    void reset() noexcept {
        failure_count_ = 0;
        open_ = false;
    }

private:
    std::uint32_t failure_count_ = 0;
    bool open_ = false;
};

}  // namespace hdcp23
