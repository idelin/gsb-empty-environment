#pragma once

#include "p25_security/common.hpp"

namespace p25sec {

enum class MiLfsrWindow {
    First64Bits,
    Last64Bits,
};

class Lfsr64 {
public:
    static constexpr int kDegree = 64;
    static constexpr std::uint64_t kHighBit = 1ULL << 63;

    // Lower-degree terms of
    // x^64 + x^62 + x^46 + x^38 + x^27 + x^15 + 1.
    static constexpr std::uint64_t kPolynomialLowerMask =
        (1ULL << 62) | (1ULL << 46) | (1ULL << 38) |
        (1ULL << 27) | (1ULL << 15) | 1ULL;

    explicit Lfsr64(std::uint64_t seed = 0x5A5A5A5A5A5A5A5AULL) noexcept;

    std::uint64_t state() const noexcept { return state_; }
    void reseed(std::uint64_t seed) noexcept { state_ = seed; }

    std::uint64_t step() noexcept;
    std::uint64_t advance(std::size_t steps) noexcept;

    static std::uint64_t next_state(std::uint64_t state) noexcept;
    static std::array<int, 6> tap_exponents() noexcept;

private:
    std::uint64_t state_;
};

bool mi_is_zero(const Mi& mi) noexcept;

Mi roll_mi(const Mi& current, std::size_t superframes = 1,
           MiLfsrWindow window = MiLfsrWindow::First64Bits);

class MiRoller {
public:
    MiRoller(const Mi& initial, MiLfsrWindow window = MiLfsrWindow::First64Bits) noexcept;

    const Mi& current() const noexcept { return current_; }
    std::uint64_t lfsr_state() const noexcept { return lfsr_.state(); }
    MiLfsrWindow window() const noexcept { return window_; }

    Mi advance(std::size_t superframes = 1);

private:
    Mi current_;
    Lfsr64 lfsr_;
    MiLfsrWindow window_;
};

} // namespace p25sec
