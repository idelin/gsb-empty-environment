#ifndef AMDVI_UTIL_HPP
#define AMDVI_UTIL_HPP

#include <algorithm>
#include <cstdint>
#include <vector>

#include "amdvi.hpp"
#include "amdvi_layout.hpp"

namespace amdvi {
namespace detail {

inline bool isAligned(uint64_t value, unsigned shift) {
    return (value & ((uint64_t{1} << shift) - 1u)) == 0;
}

inline bool readLe32(const IPhysicalMemory& memory, uint64_t address,
                     uint32_t& value) {
    uint8_t bytes[4] = {};
    if (!memory.read(address, bytes, sizeof(bytes))) {
        return false;
    }
    value = static_cast<uint32_t>(bytes[0]) |
            (static_cast<uint32_t>(bytes[1]) << 8) |
            (static_cast<uint32_t>(bytes[2]) << 16) |
            (static_cast<uint32_t>(bytes[3]) << 24);
    return true;
}

inline bool readLe64(const IPhysicalMemory& memory, uint64_t address,
                     uint64_t& value) {
    uint32_t low = 0;
    uint32_t high = 0;
    if (!readLe32(memory, address, low) ||
        !readLe32(memory, address + 4, high)) {
        return false;
    }
    value = static_cast<uint64_t>(low) |
            (static_cast<uint64_t>(high) << 32);
    return true;
}

inline bool rangesOverlapOrAdjacent(const PhysicalRange& a,
                                    const PhysicalRange& b) {
    return a.base <= b.limit + 1 && b.base <= a.limit + 1;
}

inline bool rangesOverlap(const PhysicalRange& a, const PhysicalRange& b) {
    return a.base <= b.limit && b.base <= a.limit;
}

inline bool containsRange(const std::vector<PhysicalRange>& ranges,
                          const PhysicalRange& target) {
    for (const PhysicalRange& range : ranges) {
        if (range.base <= target.base && range.limit >= target.limit) {
            return true;
        }
        if (range.base > target.base) {
            break;
        }
    }
    return false;
}

inline std::vector<PhysicalRange>
mergeRanges(std::vector<PhysicalRange> ranges) {
    std::sort(ranges.begin(), ranges.end(),
              [](const PhysicalRange& a, const PhysicalRange& b) {
                  if (a.base != b.base) {
                      return a.base < b.base;
                  }
                  return a.limit < b.limit;
              });
    std::vector<PhysicalRange> merged;
    for (const PhysicalRange& range : ranges) {
        if (!merged.empty() &&
            rangesOverlapOrAdjacent(merged.back(), range)) {
            merged.back().limit = std::max(merged.back().limit, range.limit);
            merged.back().readable =
                merged.back().readable || range.readable;
            merged.back().writable =
                merged.back().writable || range.writable;
        } else {
            merged.push_back(range);
        }
    }
    return merged;
}

// Returns the bit position of the lowest set bit in [lo, hi], or -1 when the
// whole field is zero. This implements the AMD-Vi "first 1 after leading 0"
// large-page encoding.
inline int lowestSetBit(uint64_t value, unsigned lo, unsigned hi) {
    for (unsigned bit = lo; bit <= hi; ++bit) {
        if ((value & (uint64_t{1} << bit)) != 0) {
            return static_cast<int>(bit);
        }
    }
    return -1;
}

} // namespace detail
} // namespace amdvi

#endif
