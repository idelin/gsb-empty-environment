#pragma once

#include <cstdint>

namespace simcrypt {

// Result of a non-mutating CP_number window evaluation.
enum class CpVerdict {
    First,     // no CP observed for this (channel, stream) yet
    New,       // forward advance inside the wrap window
    Duplicate, // exact replay of an accepted CP inside the window
    Stale,     // old cycle / late CP outside the accepted forward chain
    Jump       // forward leap larger than the configured window
};

const char* cpVerdictName(CpVerdict verdict) noexcept;

// Tracks a 16-bit crypto-period counter per (ECM_channel_id,
// ECM_stream_id) with modular wrap handling (0xFFFF -> 0x0000) and a
// replay bitmap over the last `window` accepted CPs.
//
// The evaluator is const: a rejected candidate never mutates state, so an
// authentication failure or a replay cannot advance the window.
class CpReplayWindow {
public:
    static constexpr unsigned kMaxWindow = 64;

    explicit CpReplayWindow(unsigned window = 32) noexcept
        : window_(window == 0 ? 1 : (window > kMaxWindow ? kMaxWindow : window)) {}

    bool initialized() const noexcept { return initialized_; }
    std::uint16_t lastCp() const noexcept { return last_cp_; }
    unsigned windowSize() const noexcept { return window_; }

    void reset() noexcept {
        initialized_ = false;
        last_cp_ = 0;
        bitmap_ = 0;
    }

    CpVerdict evaluate(std::uint16_t cp) const noexcept {
        if (!initialized_) {
            return CpVerdict::First;
        }

        // Circular signed distance in [-32768, 32767].
        int distance = static_cast<int>(cp) - static_cast<int>(last_cp_);
        if (distance > 32767) {
            distance -= 65536;
        } else if (distance < -32768) {
            distance += 65536;
        }

        if (distance == 0) {
            return CpVerdict::Duplicate;
        }

        if (distance > 0) {
            return static_cast<unsigned>(distance) <= window_
                       ? CpVerdict::New
                       : CpVerdict::Jump;
        }

        const unsigned behind = static_cast<unsigned>(-distance);
        if (behind > window_) {
            return CpVerdict::Stale;
        }
        const std::uint64_t bit = std::uint64_t{1} << behind;
        return (bitmap_ & bit) != 0 ? CpVerdict::Duplicate
                                    : CpVerdict::Stale;
    }

    // Commit a candidate that evaluate() reported as First or New.
    void commit(std::uint16_t cp) noexcept {
        if (!initialized_) {
            initialized_ = true;
            last_cp_ = cp;
            bitmap_ = 1;  // bit 0 marks last_cp_
            return;
        }

        int distance = static_cast<int>(cp) - static_cast<int>(last_cp_);
        if (distance > 32767) {
            distance -= 65536;
        } else if (distance < -32768) {
            distance += 65536;
        }
        const unsigned advance = static_cast<unsigned>(distance);

        std::uint64_t shifted =
            (advance >= 64) ? 0 : (bitmap_ << advance);
        bitmap_ = shifted | std::uint64_t{1};
        if (window_ < 64) {
            bitmap_ &= (std::uint64_t{1} << window_) - 1;
        }
        last_cp_ = cp;
    }

private:
    unsigned window_;
    bool initialized_ = false;
    std::uint16_t last_cp_ = 0;
    // Bit k (0 <= k < window_) is set when CP (last_cp_ - k) mod 65536 was
    // accepted; bit 0 always marks last_cp_.
    std::uint64_t bitmap_ = 0;
};

inline const char* cpVerdictName(CpVerdict verdict) noexcept {
    switch (verdict) {
        case CpVerdict::First: return "first";
        case CpVerdict::New: return "new";
        case CpVerdict::Duplicate: return "duplicate";
        case CpVerdict::Stale: return "stale";
        case CpVerdict::Jump: return "jump_out_of_window";
    }
    return "unknown";
}

}  // namespace simcrypt
