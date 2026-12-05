#pragma once

#include <cstddef>
#include <cstdint>

namespace cbt::persistence {

inline constexpr char kMagic[8] = {'C', 'B', 'T', 'D', 'I', 'R', 'T', 'Y'};
inline constexpr uint32_t kVersion = 1u;
inline constexpr uint32_t kHeaderSize = 80u;
inline constexpr uint32_t kFlagInUse = 0x00000001u;

inline constexpr std::size_t kMagicOffset = 0;
inline constexpr std::size_t kVersionOffset = 8;
inline constexpr std::size_t kHeaderSizeOffset = 12;
inline constexpr std::size_t kFlagsOffset = 16;
inline constexpr std::size_t kReservedOffset = 20;
inline constexpr std::size_t kVolumeSizeOffset = 24;
inline constexpr std::size_t kBlockSizeOffset = 32;
inline constexpr std::size_t kReserved2Offset = 36;
inline constexpr std::size_t kSnapshotCountOffset = 40;
inline constexpr std::size_t kPayloadOffsetOffset = 48;
inline constexpr std::size_t kPayloadSizeOffset = 56;
inline constexpr std::size_t kPayloadCrcOffset = 64;
inline constexpr std::size_t kHeaderCrcOffset = 72;

inline uint32_t readLittleEndian32(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) |
           (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) |
           (static_cast<uint32_t>(data[3]) << 24);
}

inline uint64_t readLittleEndian64(const uint8_t* data) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(data[static_cast<std::size_t>(i)]) << (8 * i);
    }
    return value;
}

inline void writeLittleEndian32(uint8_t* data, uint32_t value) {
    data[0] = static_cast<uint8_t>(value & 0xffu);
    data[1] = static_cast<uint8_t>((value >> 8) & 0xffu);
    data[2] = static_cast<uint8_t>((value >> 16) & 0xffu);
    data[3] = static_cast<uint8_t>((value >> 24) & 0xffu);
}

inline void writeLittleEndian64(uint8_t* data, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        data[static_cast<std::size_t>(i)] =
            static_cast<uint8_t>((value >> (8 * i)) & 0xffULL);
    }
}

inline uint64_t fnv1a64(const uint8_t* data, std::size_t length) {
    uint64_t hash = 0xcbf29ce484222325ULL;
    constexpr uint64_t kPrime = 0x100000001b3ULL;
    for (std::size_t i = 0; i < length; ++i) {
        hash ^= static_cast<uint64_t>(data[i]);
        hash *= kPrime;
    }
    return hash;
}

} // namespace cbt::persistence
