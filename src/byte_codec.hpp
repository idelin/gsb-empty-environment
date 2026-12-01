#pragma once

// Little-endian decoding and bounds-checked byte spans used by every parser.
// All on-disk Btrfs integers are little-endian; explicit decoding avoids
// alignment faults and unaligned UB on packed structures.

#include <cstdint>
#include <cstring>
#include <cstddef>

namespace btrfs_guard::codec {

inline std::uint8_t loadU8(const std::uint8_t* p) { return *p; }

inline std::uint16_t loadLe16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(p[0]) |
        (static_cast<std::uint16_t>(p[1]) << 8));
}

inline std::uint32_t loadLe32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t loadLe64(const std::uint8_t* p) {
    return static_cast<std::uint64_t>(p[0]) |
           (static_cast<std::uint64_t>(p[1]) << 8) |
           (static_cast<std::uint64_t>(p[2]) << 16) |
           (static_cast<std::uint64_t>(p[3]) << 24) |
           (static_cast<std::uint64_t>(p[4]) << 32) |
           (static_cast<std::uint64_t>(p[5]) << 40) |
           (static_cast<std::uint64_t>(p[6]) << 48) |
           (static_cast<std::uint64_t>(p[7]) << 56);
}

inline void storeLe16(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFU);
}

inline void storeLe32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFU);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFU);
}

inline void storeLe64(std::uint8_t* p, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFU);
    }
}

inline bool isPowerOfTwo(std::uint64_t value) {
    return value != 0 && (value & (value - 1U)) == 0;
}

// Overflow-safe addition of two u64 values. Returns true on overflow.
inline bool addOverflowU64(std::uint64_t a, std::uint64_t b,
                           std::uint64_t& result) {
    result = a + b;
    return result < a;
}

// A non-owning, bounds-checked view over a contiguous byte range.
class ByteSpan {
public:
    ByteSpan() = default;
    ByteSpan(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    const std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool valid() const { return data_ != nullptr; }

    bool range(std::size_t offset, std::size_t length,
               const std::uint8_t*& out) const {
        if (offset > size_ || length > size_ - offset) {
            return false;
        }
        out = data_ + offset;
        return true;
    }

    bool span(std::size_t offset, std::size_t length, ByteSpan& out) const {
        const std::uint8_t* ptr = nullptr;
        if (!range(offset, length, ptr)) {
            return false;
        }
        out = ByteSpan(ptr, length);
        return true;
    }

    bool u8(std::size_t offset, std::uint8_t& value) const {
        const std::uint8_t* ptr = nullptr;
        if (!range(offset, 1, ptr)) {
            return false;
        }
        value = *ptr;
        return true;
    }

    bool le16(std::size_t offset, std::uint16_t& value) const {
        const std::uint8_t* ptr = nullptr;
        if (!range(offset, 2, ptr)) {
            return false;
        }
        value = loadLe16(ptr);
        return true;
    }

    bool le32(std::size_t offset, std::uint32_t& value) const {
        const std::uint8_t* ptr = nullptr;
        if (!range(offset, 4, ptr)) {
            return false;
        }
        value = loadLe32(ptr);
        return true;
    }

    bool le64(std::size_t offset, std::uint64_t& value) const {
        const std::uint8_t* ptr = nullptr;
        if (!range(offset, 8, ptr)) {
            return false;
        }
        value = loadLe64(ptr);
        return true;
    }

    bool bytes(std::size_t offset, std::size_t length,
               const std::uint8_t*& out) const {
        return range(offset, length, out);
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

} // namespace btrfs_guard::codec
