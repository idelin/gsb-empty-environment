#pragma once

#include "writecache/writecache.hpp"

#include <cstring>

namespace writecache::detail {

inline constexpr uint32_t kCacheFormatVersion = 1U;
inline constexpr uint32_t kCacheHeaderSize = 128U;
inline constexpr uint32_t kSlotHeaderSize = 64U;
inline constexpr uint32_t kFrameSize = kSlotHeaderSize + kSectorSize;
inline constexpr uint32_t kCacheHeaderCrcOffset = 56U;
inline constexpr uint32_t kSlotHeaderCrcOffset = 48U;

inline constexpr char kCacheMagic[8] = {'W', 'C', 'C', 'A', 'C', 'H', 'E', '1'};
inline constexpr char kSlotMagic[8] = {'W', 'C', 'S', 'L', 'O', 'T', '0', '1'};

inline uint64_t slotOffset(uint32_t slot_index) {
    return static_cast<uint64_t>(kCacheHeaderSize) +
           static_cast<uint64_t>(slot_index) * static_cast<uint64_t>(kFrameSize);
}

inline uint32_t crc32(const uint8_t* data, size_t length) {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < length; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (uint32_t bit = 0; bit < 8U; ++bit) {
            const uint32_t mask = (crc & 1U) != 0U ? 0xEDB88320U : 0U;
            crc = (crc >> 1) ^ mask;
        }
    }
    return ~crc;
}

inline void putU16(uint8_t* destination, uint16_t value) {
    destination[0] = static_cast<uint8_t>(value & 0xFFU);
    destination[1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
}

inline void putU32(uint8_t* destination, uint32_t value) {
    destination[0] = static_cast<uint8_t>(value & 0xFFU);
    destination[1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    destination[2] = static_cast<uint8_t>((value >> 16) & 0xFFU);
    destination[3] = static_cast<uint8_t>((value >> 24) & 0xFFU);
}

inline void putU64(uint8_t* destination, uint64_t value) {
    for (uint32_t i = 0; i < 8U; ++i) {
        destination[i] = static_cast<uint8_t>((value >> (8U * i)) & 0xFFU);
    }
}

inline uint16_t getU16(const uint8_t* source) {
    return static_cast<uint16_t>(static_cast<uint16_t>(source[0]) |
                                  (static_cast<uint16_t>(source[1]) << 8));
}

inline uint32_t getU32(const uint8_t* source) {
    return static_cast<uint32_t>(source[0]) |
           (static_cast<uint32_t>(source[1]) << 8) |
           (static_cast<uint32_t>(source[2]) << 16) |
           (static_cast<uint32_t>(source[3]) << 24);
}

inline uint64_t getU64(const uint8_t* source) {
    uint64_t value = 0;
    for (uint32_t i = 0; i < 8U; ++i) {
        value |= static_cast<uint64_t>(source[i]) << (8U * i);
    }
    return value;
}

struct CacheHeaderFields {
    uint32_t slot_count = 0;
    uint32_t sector_size = kSectorSize;
    uint32_t frame_size = kFrameSize;
    uint64_t next_seq = 1;
    uint64_t current_epoch = 1;
};

inline void encodeCacheHeader(uint8_t* buffer, const CacheHeaderFields& fields) {
    std::memset(buffer, 0, kCacheHeaderSize);
    std::memcpy(buffer, kCacheMagic, sizeof(kCacheMagic));
    putU32(buffer + 8, kCacheFormatVersion);
    putU32(buffer + 12, kCacheHeaderSize);
    putU32(buffer + 16, fields.slot_count);
    putU32(buffer + 20, fields.sector_size);
    putU32(buffer + 24, fields.frame_size);
    putU32(buffer + 28, 0U);
    putU64(buffer + 32, fields.next_seq);
    putU64(buffer + 40, fields.current_epoch);
    const uint32_t header_crc = crc32(buffer, kCacheHeaderCrcOffset);
    putU32(buffer + kCacheHeaderCrcOffset, header_crc);
}

inline bool decodeCacheHeader(const uint8_t* buffer, CacheHeaderFields& fields) {
    if (std::memcmp(buffer, kCacheMagic, sizeof(kCacheMagic)) != 0) {
        return false;
    }
    if (getU32(buffer + 8) != kCacheFormatVersion ||
        getU32(buffer + 12) != kCacheHeaderSize) {
        return false;
    }
    const uint32_t stored_crc = getU32(buffer + kCacheHeaderCrcOffset);
    if (crc32(buffer, kCacheHeaderCrcOffset) != stored_crc) {
        return false;
    }
    fields.slot_count = getU32(buffer + 16);
    fields.sector_size = getU32(buffer + 20);
    fields.frame_size = getU32(buffer + 24);
    fields.next_seq = getU64(buffer + 32);
    fields.current_epoch = getU64(buffer + 40);
    return fields.sector_size == kSectorSize && fields.frame_size == kFrameSize;
}

inline void encodeSlotFrame(uint8_t* frame, const SlotRecord& record,
                            const uint8_t* data) {
    std::memset(frame, 0, kFrameSize);
    std::memcpy(frame, kSlotMagic, sizeof(kSlotMagic));
    putU16(frame + 8, static_cast<uint16_t>(kCacheFormatVersion));
    putU16(frame + 10, static_cast<uint16_t>(kSlotHeaderSize));
    putU32(frame + 12, static_cast<uint32_t>(record.state));
    putU64(frame + 16, record.lba);
    putU64(frame + 24, record.seq);
    putU64(frame + 32, record.epoch);
    putU32(frame + 40, crc32(data, kSectorSize));
    putU32(frame + 44, record.flags);
    const uint32_t header_crc = crc32(frame, kSlotHeaderCrcOffset);
    putU32(frame + kSlotHeaderCrcOffset, header_crc);
    std::memcpy(frame + kSlotHeaderSize, data, kSectorSize);
}

inline bool decodeSlotFrame(const uint8_t* frame, SlotRecord& record,
                            uint8_t* data) {
    if (std::memcmp(frame, kSlotMagic, sizeof(kSlotMagic)) != 0) {
        return false;
    }
    if (getU16(frame + 8) != static_cast<uint16_t>(kCacheFormatVersion) ||
        getU16(frame + 10) != static_cast<uint16_t>(kSlotHeaderSize)) {
        return false;
    }
    const uint32_t stored_header_crc = getU32(frame + kSlotHeaderCrcOffset);
    if (crc32(frame, kSlotHeaderCrcOffset) != stored_header_crc) {
        return false;
    }
    const uint32_t stored_data_crc = getU32(frame + 40);
    const uint8_t* payload = frame + kSlotHeaderSize;
    if (crc32(payload, kSectorSize) != stored_data_crc) {
        return false;
    }
    const uint32_t state_value = getU32(frame + 12);
    if (state_value > static_cast<uint32_t>(SlotState::Writeback)) {
        return false;
    }
    record.state = static_cast<SlotState>(state_value);
    record.lba = getU64(frame + 16);
    record.seq = getU64(frame + 24);
    record.epoch = getU64(frame + 32);
    record.flags = getU32(frame + 44);
    std::memcpy(data, payload, kSectorSize);
    return true;
}

} // namespace writecache::detail
