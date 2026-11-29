#pragma once

#include <cstdint>

namespace ibrc {

// InfiniBand/RoCEv2 packet sequence numbers occupy 24 bits.  All ordering
// decisions must be made in the signed circular space [-2^23, 2^23 - 1].
inline constexpr std::uint32_t kPsnBits = 24;
inline constexpr std::uint32_t kPsnModulus = 1u << kPsnBits;
inline constexpr std::uint32_t kPsnMask = kPsnModulus - 1u;
inline constexpr std::int32_t kPsnHalfSpace =
    static_cast<std::int32_t>(kPsnModulus / 2u);

constexpr std::uint32_t psn_normalize(std::uint32_t psn) noexcept {
    return psn & kPsnMask;
}

constexpr std::uint32_t psn_add(std::uint32_t psn, std::uint32_t count) noexcept {
    return (psn + (count & kPsnMask)) & kPsnMask;
}

constexpr std::uint32_t psn_sub(std::uint32_t psn, std::uint32_t count) noexcept {
    return (psn - (count & kPsnMask)) & kPsnMask;
}

// Signed distance lhs - rhs in the 24-bit ring.
// The half-space boundary is deliberately mapped to a negative (old) value:
// two PSNs exactly 2^23 apart are ambiguous by definition.
constexpr std::int32_t psn_delta(std::uint32_t lhs, std::uint32_t rhs) noexcept {
    const std::uint32_t distance = (lhs - rhs) & kPsnMask;
    return distance >= static_cast<std::uint32_t>(kPsnHalfSpace)
               ? static_cast<std::int32_t>(distance) -
                     static_cast<std::int32_t>(kPsnModulus)
               : static_cast<std::int32_t>(distance);
}

constexpr bool psn_before(std::uint32_t lhs, std::uint32_t rhs) noexcept {
    return psn_delta(lhs, rhs) < 0;
}

constexpr bool psn_after(std::uint32_t lhs, std::uint32_t rhs) noexcept {
    return psn_delta(lhs, rhs) > 0;
}

enum class PsnOrder : std::uint8_t {
    Before,
    Equal,
    After,
};

constexpr PsnOrder psn_compare(std::uint32_t lhs, std::uint32_t rhs) noexcept {
    const std::int32_t delta = psn_delta(lhs, rhs);
    if (delta < 0) {
        return PsnOrder::Before;
    }
    if (delta > 0) {
        return PsnOrder::After;
    }
    return PsnOrder::Equal;
}

enum class PsnClass : std::uint8_t {
    Duplicate,
    Expected,
    Future,
};

constexpr PsnClass psn_classify(std::uint32_t psn,
                                std::uint32_t expected) noexcept {
    const std::int32_t delta = psn_delta(psn, expected);
    if (delta < 0) {
        return PsnClass::Duplicate;
    }
    if (delta > 0) {
        return PsnClass::Future;
    }
    return PsnClass::Expected;
}

// Inclusive-free window test: is psn in [start, start + length)?
constexpr bool psn_in_window(std::uint32_t psn, std::uint32_t start,
                             std::uint32_t length) noexcept {
    if (length == 0) {
        return false;
    }
    const std::int32_t offset = psn_delta(psn, start);
    return offset >= 0 &&
           static_cast<std::uint32_t>(offset) < (length & kPsnMask);
}

}  // namespace ibrc
