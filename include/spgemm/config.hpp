#pragma once

#include <cstdint>
#include <string>

#include "spgemm/error.hpp"

namespace spgemm {

// Public index type. The whole library stores compressed indices as signed 32-bit
// integers and performs every arithmetic operation on indices in 64-bit first.
using index_t = int32_t;

// Dimension / count type used for shape metadata and loop counters.
using dim_t = int64_t;

inline constexpr int64_t kIndexMax = static_cast<int64_t>(INT32_MAX);
inline constexpr int64_t kIndexMin = static_cast<int64_t>(INT32_MIN);

// Accuracy contract required by the task statement (relative error vs an
// independent float64 reference accumulation).
inline constexpr double kRequiredRelativeTolerance = 1.0e-12;

inline constexpr int kVersionMajor = 1;
inline constexpr int kVersionMinor = 0;
inline constexpr int kVersionPatch = 0;

inline std::string version_string() {
    return std::to_string(kVersionMajor) + '.' + std::to_string(kVersionMinor) +
           '.' + std::to_string(kVersionPatch);
}

// Narrow a non-negative 64-bit index/offset to int32_t, rejecting overflow.
inline index_t checked_index(int64_t value, const char* context) {
    if (value < 0 || value > kIndexMax) {
        throw IndexOverflowError(std::string("int32_t index overflow in ") + context +
                                 ": value=" + std::to_string(value) +
                                 " exceeds [0, INT32_MAX]");
    }
    return static_cast<index_t>(value);
}

// Checked addition of two non-negative counts used for prefix sums.
inline int64_t checked_add_counts(int64_t lhs, int64_t rhs, const char* context) {
    if (lhs < 0 || rhs < 0 || lhs > kIndexMax || rhs > kIndexMax ||
        lhs > kIndexMax - rhs) {
        throw IndexOverflowError(std::string("int32_t offset overflow while computing ") +
                                 context + ": " + std::to_string(lhs) + " + " +
                                 std::to_string(rhs));
    }
    return lhs + rhs;
}

}  // namespace spgemm
