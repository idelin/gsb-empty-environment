#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <vector>

#include "ddp_comm/types.hpp"

namespace ddp {

// One deterministic elementwise combine step.  The operation order is fully
// fixed by the schedule (ring hop order or fixed tree child order), so the
// floating-point association never depends on thread scheduling.
inline Float combineValues(ReduceOp op, Float accumulator, Float value) {
    switch (op) {
        case ReduceOp::Sum:
        case ReduceOp::Avg:
            return accumulator + value;
        case ReduceOp::Max:
            return value > accumulator ? value : accumulator;
        case ReduceOp::Min:
            return value < accumulator ? value : accumulator;
    }
    return accumulator;
}

// acc[i] = combine(op, acc[i], src[i]) for every element.
inline void reduceElementwise(ReduceOp op, Float* acc, const Float* src,
                              std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        acc[i] = combineValues(op, acc[i], src[i]);
    }
}

inline void scaleElementwise(Float* data, std::size_t count, Float factor) {
    for (std::size_t i = 0; i < count; ++i) {
        data[i] = data[i] * factor;
    }
}

inline bool bitwiseEqual(const std::vector<Float>& lhs,
                         const std::vector<Float>& rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    if (lhs.empty()) {
        return true;
    }
    return std::memcmp(lhs.data(), rhs.data(), lhs.size() * sizeof(Float)) == 0;
}

inline bool nearlyEqual(Float lhs, Float rhs, Float tolerance) {
    Float diff = std::fabs(lhs - rhs);
    Float scale = std::max(std::fabs(lhs), std::fabs(rhs));
    return diff <= tolerance * std::max(Float{1.0}, scale);
}

inline bool tensorsNear(const std::vector<Float>& lhs,
                        const std::vector<Float>& rhs, Float tolerance) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        if (!nearlyEqual(lhs[i], rhs[i], tolerance)) {
            return false;
        }
    }
    return true;
}

// Global reference reduction over ranks in fixed rank order 0..N-1.
// AVG is computed as a float left-fold sum followed by a single division by
// N, matching the library's deterministic finalization.
inline std::vector<Float> referenceAllReduce(const TensorSet& inputs,
                                             ReduceOp op) {
    const int ranks = static_cast<int>(inputs.size());
    if (ranks == 0) {
        return {};
    }
    const std::size_t length = inputs[0].size();
    for (const auto& tensor : inputs) {
        if (tensor.size() != length) {
            throw DdpError("referenceAllReduce: all rank tensors must have the same length");
        }
    }

    std::vector<Float> result(length, Float{0});
    if (op == ReduceOp::Max) {
        result = inputs[0];
        for (int r = 1; r < ranks; ++r) {
            reduceElementwise(ReduceOp::Max, result.data(), inputs[static_cast<std::size_t>(r)].data(),
                              length);
        }
    } else if (op == ReduceOp::Min) {
        result = inputs[0];
        for (int r = 1; r < ranks; ++r) {
            reduceElementwise(ReduceOp::Min, result.data(), inputs[static_cast<std::size_t>(r)].data(),
                              length);
        }
    } else {
        for (int r = 0; r < ranks; ++r) {
            reduceElementwise(ReduceOp::Sum, result.data(), inputs[static_cast<std::size_t>(r)].data(),
                              length);
        }
        if (op == ReduceOp::Avg) {
            scaleElementwise(result.data(), length, Float{1.0} / static_cast<Float>(ranks));
        }
    }
    return result;
}

}  // namespace ddp
