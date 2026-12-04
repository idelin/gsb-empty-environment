#pragma once

#include <cstdint>
#include <limits>
#include <stdexcept>

namespace dd {

// Integer multiplicity used by a Z-set.
using Diff = std::int64_t;

#if defined(__SIZEOF_INT128__)
using WideDiff = __int128;
#else
using WideDiff = long double;
#endif

inline Diff AddDiff(Diff lhs, Diff rhs) {
#if defined(__SIZEOF_INT128__)
    const WideDiff sum = static_cast<WideDiff>(lhs) + static_cast<WideDiff>(rhs);
    if (sum < static_cast<WideDiff>(std::numeric_limits<Diff>::min()) ||
        sum > static_cast<WideDiff>(std::numeric_limits<Diff>::max())) {
        throw std::overflow_error("diff addition overflow");
    }
    return static_cast<Diff>(sum);
#else
    if ((rhs > 0 && lhs > std::numeric_limits<Diff>::max() - rhs) ||
        (rhs < 0 && lhs < std::numeric_limits<Diff>::min() - rhs)) {
        throw std::overflow_error("diff addition overflow");
    }
    return static_cast<Diff>(lhs + rhs);
#endif
}

inline Diff SubDiff(Diff lhs, Diff rhs) {
#if defined(__SIZEOF_INT128__)
    const WideDiff result =
        static_cast<WideDiff>(lhs) - static_cast<WideDiff>(rhs);
    if (result < static_cast<WideDiff>(std::numeric_limits<Diff>::min()) ||
        result > static_cast<WideDiff>(std::numeric_limits<Diff>::max())) {
        throw std::overflow_error("diff subtraction overflow");
    }
    return static_cast<Diff>(result);
#else
    if ((rhs < 0 && lhs > std::numeric_limits<Diff>::max() + rhs) ||
        (rhs > 0 && lhs < std::numeric_limits<Diff>::min() + rhs)) {
        throw std::overflow_error("diff subtraction overflow");
    }
    return static_cast<Diff>(lhs - rhs);
#endif
}

inline Diff MultiplyDiff(Diff lhs, Diff rhs) {
#if defined(__SIZEOF_INT128__)
    const WideDiff product =
        static_cast<WideDiff>(lhs) * static_cast<WideDiff>(rhs);
    if (product < static_cast<WideDiff>(std::numeric_limits<Diff>::min()) ||
        product > static_cast<WideDiff>(std::numeric_limits<Diff>::max())) {
        throw std::overflow_error("diff multiplication overflow");
    }
    return static_cast<Diff>(product);
#else
    if (lhs == 0 || rhs == 0) {
        return 0;
    }
    if (lhs == -1) {
        if (rhs == std::numeric_limits<Diff>::min()) {
            throw std::overflow_error("diff multiplication overflow");
        }
        return static_cast<Diff>(-rhs);
    }
    if (rhs == -1) {
        if (lhs == std::numeric_limits<Diff>::min()) {
            throw std::overflow_error("diff multiplication overflow");
        }
        return static_cast<Diff>(-lhs);
    }
    const long double product =
        static_cast<long double>(lhs) * static_cast<long double>(rhs);
    if (product < static_cast<long double>(std::numeric_limits<Diff>::min()) ||
        product > static_cast<long double>(std::numeric_limits<Diff>::max())) {
        throw std::overflow_error("diff multiplication overflow");
    }
    return static_cast<Diff>(lhs * rhs);
#endif
}

}  // namespace dd
