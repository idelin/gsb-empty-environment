#pragma once

#include <cstdint>
#include <cstring>

namespace wapi {

// Portable unsigned 128-bit integer built only from standard fixed-width types.
// Big-endian byte order is used when (de)serialising the on-wire packet number.
class U128 {
public:
    constexpr U128() noexcept = default;
    constexpr U128(uint64_t hi, uint64_t lo) noexcept : hi_(hi), lo_(lo) {}

    static constexpr U128 zero() noexcept { return U128(0, 0); }

    static U128 fromBytesBe(const uint8_t p[16]) noexcept {
        uint64_t hi = 0, lo = 0;
        for (int i = 0; i < 8; ++i) hi = (hi << 8) | p[i];
        for (int i = 0; i < 8; ++i) lo = (lo << 8) | p[8 + i];
        return U128(hi, lo);
    }

    void toBytesBe(uint8_t p[16]) const noexcept {
        uint64_t h = hi_;
        for (int i = 7; i >= 0; --i) {
            p[i] = uint8_t(h);
            h >>= 8;
        }
        uint64_t tmp = lo_;
        for (int i = 15; i >= 8; --i) {
            p[i] = uint8_t(tmp);
            tmp >>= 8;
        }
    }

    constexpr uint64_t hi() const noexcept { return hi_; }
    constexpr uint64_t lo() const noexcept { return lo_; }
    constexpr bool isZero() const noexcept { return hi_ == 0 && lo_ == 0; }

    constexpr bool operator==(const U128& o) const noexcept {
        return hi_ == o.hi_ && lo_ == o.lo_;
    }
    constexpr bool operator!=(const U128& o) const noexcept { return !(*this == o); }
    constexpr bool operator<(const U128& o) const noexcept {
        return hi_ != o.hi_ ? hi_ < o.hi_ : lo_ < o.lo_;
    }
    constexpr bool operator<=(const U128& o) const noexcept { return !(o < *this); }
    constexpr bool operator>(const U128& o) const noexcept { return o < *this; }
    constexpr bool operator>=(const U128& o) const noexcept { return !(*this < o); }

    U128& operator+=(uint64_t v) noexcept {
        const uint64_t newLo = lo_ + v;
        if (newLo < lo_) ++hi_;  // carry
        lo_ = newLo;
        return *this;
    }
    U128 operator+(uint64_t v) const noexcept {
        U128 r = *this;
        r += v;
        return r;
    }
    constexpr uint8_t leastSignificantBit() const noexcept { return uint8_t(lo_ & 1u); }

private:
    uint64_t hi_ = 0;
    uint64_t lo_ = 0;
};

}  // namespace wapi
