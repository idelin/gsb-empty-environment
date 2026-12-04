#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace xlog {

using Lsn = std::uint64_t;
using ObjectId = std::uint64_t;

inline constexpr Lsn kInvalidLsn = 0;
inline constexpr Lsn kMaxLsn = static_cast<Lsn>(-1);

// A single logical metadata modification submitted by a filesystem transaction.
struct Transaction {
    ObjectId object_id{0};
    std::vector<std::uint8_t> payload;
};

// Embedding filesystem supplies this callback to write an object's latest dirty
// vector back to its primary on-disk location. Returning false signals I/O
// failure; the AIL entry is retained and retried later.
using WritebackSink =
    std::function<bool(ObjectId, const std::vector<std::uint8_t>&)>;

using Clock = std::chrono::steady_clock;

}  // namespace xlog
