#pragma once

#include <cstdint>
#include <functional>
#include <tuple>

namespace dd {

// A point in the two-dimensional logical time lattice (epoch, iteration).
// The partial order is the product order: (e1,i1) <= (e2,i2) iff
// e1 <= e2 and i1 <= i2.  Consequently join/lub is component-wise maximum.
struct Timestamp {
    std::uint64_t epoch = 0;
    std::uint64_t iter = 0;
};

inline bool operator==(const Timestamp& lhs, const Timestamp& rhs) noexcept {
    return lhs.epoch == rhs.epoch && lhs.iter == rhs.iter;
}

inline bool operator!=(const Timestamp& lhs, const Timestamp& rhs) noexcept {
    return !(lhs == rhs);
}

// Lexicographic order is a convenient linear extension of the product order.
// It is used only for deterministic storage/iteration, never as the partial
// order itself.
inline bool operator<(const Timestamp& lhs, const Timestamp& rhs) noexcept {
    return std::tie(lhs.epoch, lhs.iter) < std::tie(rhs.epoch, rhs.iter);
}

inline bool PartialLessEqual(const Timestamp& lhs, const Timestamp& rhs) noexcept {
    return lhs.epoch <= rhs.epoch && lhs.iter <= rhs.iter;
}

inline bool PartialLess(const Timestamp& lhs, const Timestamp& rhs) noexcept {
    return PartialLessEqual(lhs, rhs) && lhs != rhs;
}

// Least upper bound on the product lattice.
inline Timestamp Join(const Timestamp& lhs, const Timestamp& rhs) noexcept {
    return Timestamp{
        lhs.epoch > rhs.epoch ? lhs.epoch : rhs.epoch,
        lhs.iter > rhs.iter ? lhs.iter : rhs.iter};
}

// Greatest lower bound on the product lattice.
inline Timestamp Meet(const Timestamp& lhs, const Timestamp& rhs) noexcept {
    return Timestamp{
        lhs.epoch < rhs.epoch ? lhs.epoch : rhs.epoch,
        lhs.iter < rhs.iter ? lhs.iter : rhs.iter};
}

}  // namespace dd
