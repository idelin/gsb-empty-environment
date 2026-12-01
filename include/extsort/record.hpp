#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace extsort {

// A variable-length key/value record. `seq` holds the engine-assigned
// monotonic input sequence number used for stable tie breaking; records
// handed in by callers may leave it at zero.
struct Record {
    std::string key;
    std::string value;
    std::uint64_t seq = 0;

    std::size_t wire_size() const noexcept {
        // u32 key len, key, u32 value len, value, u64 sequence number.
        return 4 + key.size() + 4 + value.size() + 8;
    }

    bool operator==(const Record& other) const noexcept {
        return key == other.key && value == other.value && seq == other.seq;
    }
};

// Stable total order: key lexicographically, then input sequence number.
struct StableCompare {
    bool operator()(const Record& a, const Record& b) const noexcept {
        if (a.key != b.key) return a.key < b.key;
        return a.seq < b.seq;
    }
};

// Convenience helpers for the common case where values are little-endian
// signed 64-bit integers (used by Sum/Min/Max aggregation).
inline std::string encode_i64(std::int64_t v) {
    std::string out(8, '\0');
    std::memcpy(out.data(), &v, sizeof(v));
    return out;
}

inline std::int64_t decode_i64(const std::string& bytes) noexcept {
    if (bytes.size() < sizeof(std::int64_t)) return 0;
    std::int64_t v = 0;
    std::memcpy(&v, bytes.data(), sizeof(v));
    return v;
}

} // namespace extsort
