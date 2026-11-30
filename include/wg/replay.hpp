#pragma once

#include "wg/common.hpp"

#include <array>

namespace wg {

inline constexpr std::size_t REPLAY_WINDOW_BITS = 2048;

// WireGuard receive window: 2048 bits, bit 0 is the highest accepted
// sequence number, bit d is highest-d.
class ReplayWindow {
public:
    static constexpr std::size_t kBits = REPLAY_WINDOW_BITS;
    static constexpr std::size_t kWords = kBits / 64;

    bool accept(std::uint64_t sequence);
    bool initialized() const noexcept { return initialized_; }
    std::uint64_t highest() const noexcept { return highest_; }
    void reset() noexcept;

private:
    bool test(std::size_t distance) const noexcept;
    void set(std::size_t distance) noexcept;
    void shift(std::uint64_t distance) noexcept;

    bool initialized_ = false;
    std::uint64_t highest_ = 0;
    std::array<std::uint64_t, kWords> bitmap_{};
};

}  // namespace wg
