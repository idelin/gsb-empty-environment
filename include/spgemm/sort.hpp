#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "spgemm/config.hpp"

namespace spgemm {
namespace detail {

// Hybrid column-index sorter for CSR output rows.
//
// Small rows use std::sort (low fixed overhead); large rows use an LSD
// radix sort over four 8-bit digits (O(n) sequential passes). Column indices
// are non-negative int32 values, so no sign handling is needed. `temp` must
// point to at least `count` int32 elements owned by the caller. After return
// the sorted indices are in [begin, begin + count); radix passes are even so
// the final result lands back in the source buffer.
inline void sort_column_indices(index_t* begin, index_t* temp, int64_t count) {
    if (count <= 1) return;
    if (count <= 64) {
        std::sort(begin, begin + count);
        return;
    }

    index_t* source = begin;
    index_t* target = temp;
    for (int shift = 0; shift < 32; shift += 8) {
        std::array<uint32_t, 256> bucket{};
        for (int64_t i = 0; i < count; ++i) {
            const uint32_t digit =
                (static_cast<uint32_t>(source[i]) >> static_cast<unsigned>(shift)) &
                0xFFu;
            ++bucket[digit];
        }
        std::array<uint32_t, 256> offset{};
        uint32_t running = 0;
        for (uint32_t d = 0; d < 256; ++d) {
            offset[d] = running;
            running += bucket[d];
        }
        for (int64_t i = 0; i < count; ++i) {
            const uint32_t digit =
                (static_cast<uint32_t>(source[i]) >> static_cast<unsigned>(shift)) &
                0xFFu;
            target[offset[digit]++] = source[i];
        }
        std::swap(source, target);
    }
    // Four passes: source ends as begin again (swapped 4 times).
    if (source != begin) {
        for (int64_t i = 0; i < count; ++i) begin[i] = source[i];
    }
}

}  // namespace detail
}  // namespace spgemm
