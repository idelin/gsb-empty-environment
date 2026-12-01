#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace aries {

using Lsn = uint64_t;
using TxId = uint64_t;
using PageId = uint32_t;
using SlotId = uint32_t;

constexpr Lsn kInvalidLsn = 0;
constexpr Lsn kFirstLsn = 1;
constexpr PageId kInvalidPageId = UINT32_MAX;
constexpr SlotId kInvalidSlotId = UINT32_MAX;

// Fixed-size slotted page geometry.
constexpr uint32_t kPageSize = 4096;
constexpr uint32_t kPageHeaderSize = 32;
constexpr uint32_t kSlotEntrySize = 4;
constexpr uint32_t kMaxSlotsPerPage =
    (kPageSize - kPageHeaderSize) / kSlotEntrySize;

class AriesError : public std::runtime_error {
public:
    explicit AriesError(const std::string& message)
        : std::runtime_error(message) {}
};

inline uint16_t checkedU16(size_t value, const char* what) {
    if (value > 0xFFFFU) {
        throw AriesError(std::string("value out of uint16 range for ") + what);
    }
    return static_cast<uint16_t>(value);
}

inline uint32_t checkedU32(size_t value, const char* what) {
    if (value > 0xFFFFFFFFU) {
        throw AriesError(std::string("value out of uint32 range for ") + what);
    }
    return static_cast<uint32_t>(value);
}

inline uint64_t loadLeU64(const uint8_t* p) {
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i) {
        value = (value << 8) | static_cast<uint64_t>(p[i]);
    }
    return value;
}

inline uint32_t loadLeU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint16_t loadLeU16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 (static_cast<uint16_t>(p[1]) << 8));
}

inline void storeLeU64(uint8_t* p, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFFU);
    }
}

inline void storeLeU32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value & 0xFFU);
    p[1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    p[2] = static_cast<uint8_t>((value >> 16) & 0xFFU);
    p[3] = static_cast<uint8_t>((value >> 24) & 0xFFU);
}

inline void storeLeU16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value & 0xFFU);
    p[1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
}

// Physical image of one slot inside a slotted page.
struct SlotImage {
    uint16_t offset = 0;
    uint16_t length = 0;
    std::vector<uint8_t> data;

    bool operator==(const SlotImage& other) const {
        return offset == other.offset && length == other.length &&
               data == other.data;
    }
    bool operator!=(const SlotImage& other) const {
        return !(*this == other);
    }
};

}  // namespace aries
