#pragma once

#include <cstdint>
#include <algorithm>
#include <string>

namespace gsb {

// Portable unsigned 128-bit integer used for exact accumulated area and
// perimeter values.  Multiplication is performed with 32-bit limbs so that
// neither coordinate products nor their accumulation can overflow a 64-bit
// intermediate.
class Exact128 {
public:
    constexpr Exact128() noexcept = default;

    constexpr explicit Exact128(std::uint64_t value) noexcept : low_(value) {}

    static Exact128 product(std::uint64_t left, std::uint64_t right) noexcept {
        const std::uint32_t left0 = static_cast<std::uint32_t>(left);
        const std::uint32_t left1 = static_cast<std::uint32_t>(left >> 32);
        const std::uint32_t right0 = static_cast<std::uint32_t>(right);
        const std::uint32_t right1 = static_cast<std::uint32_t>(right >> 32);

        const std::uint64_t p00 = static_cast<std::uint64_t>(left0) * right0;
        const std::uint64_t p01 = static_cast<std::uint64_t>(left0) * right1;
        const std::uint64_t p10 = static_cast<std::uint64_t>(left1) * right0;
        const std::uint64_t p11 = static_cast<std::uint64_t>(left1) * right1;

        const std::uint64_t middle =
            (p00 >> 32) + static_cast<std::uint32_t>(p01) +
            static_cast<std::uint32_t>(p10);

        Exact128 result;
        result.low_ =
            static_cast<std::uint32_t>(p00) |
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(middle)) << 32);
        result.high_ =
            (middle >> 32) + (p01 >> 32) + (p10 >> 32) + p11;
        return result;
    }

    Exact128& operator+=(const Exact128& other) noexcept {
        const std::uint64_t new_low = low_ + other.low_;
        high_ += other.high_ + (new_low < low_ ? 1 : 0);
        low_ = new_low;
        return *this;
    }

    friend Exact128 operator+(Exact128 left, const Exact128& right) noexcept {
        left += right;
        return left;
    }

    bool operator==(const Exact128& other) const noexcept {
        return low_ == other.low_ && high_ == other.high_;
    }

    bool operator!=(const Exact128& other) const noexcept {
        return !(*this == other);
    }

    std::uint64_t low() const noexcept { return low_; }
    std::uint64_t high() const noexcept { return high_; }
    bool is_zero() const noexcept { return low_ == 0 && high_ == 0; }

    std::string to_decimal() const {
        std::uint32_t limbs[4] = {
            static_cast<std::uint32_t>(low_),
            static_cast<std::uint32_t>(low_ >> 32),
            static_cast<std::uint32_t>(high_),
            static_cast<std::uint32_t>(high_ >> 32),
        };

        std::string digits;
        digits.reserve(39);

        while (limbs[0] != 0 || limbs[1] != 0 || limbs[2] != 0 || limbs[3] != 0) {
            std::uint32_t remainder = 0;
            for (int limb = 3; limb >= 0; --limb) {
                const std::uint64_t current =
                    (static_cast<std::uint64_t>(remainder) << 32) | limbs[limb];
                limbs[limb] = static_cast<std::uint32_t>(current / 10);
                remainder = static_cast<std::uint32_t>(current % 10);
            }
            digits.push_back(static_cast<char>('0' + remainder));
        }

        if (digits.empty()) {
            digits.push_back('0');
        }
        std::reverse(digits.begin(), digits.end());
        return digits;
    }

private:
    std::uint64_t low_ = 0;
    std::uint64_t high_ = 0;
};

}  // namespace gsb
