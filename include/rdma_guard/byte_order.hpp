#pragma once

#include <cstdint>
#include <cstddef>

namespace rdma_guard::wire {

inline uint16_t loadBe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) |
                                 static_cast<uint16_t>(p[1]));
}

inline uint32_t loadBe24(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 16) |
           (static_cast<uint32_t>(p[1]) << 8) |
           static_cast<uint32_t>(p[2]);
}

inline uint32_t loadBe32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline uint64_t loadBe64(const uint8_t* p) noexcept {
    return (static_cast<uint64_t>(loadBe32(p)) << 32) |
           static_cast<uint64_t>(loadBe32(p + 4));
}

inline void storeBe16(uint8_t* p, uint16_t value) noexcept {
    p[0] = static_cast<uint8_t>(value >> 8);
    p[1] = static_cast<uint8_t>(value);
}

inline void storeBe24(uint8_t* p, uint32_t value) noexcept {
    p[0] = static_cast<uint8_t>(value >> 16);
    p[1] = static_cast<uint8_t>(value >> 8);
    p[2] = static_cast<uint8_t>(value);
}

inline void storeBe32(uint8_t* p, uint32_t value) noexcept {
    p[0] = static_cast<uint8_t>(value >> 24);
    p[1] = static_cast<uint8_t>(value >> 16);
    p[2] = static_cast<uint8_t>(value >> 8);
    p[3] = static_cast<uint8_t>(value);
}

inline void storeBe64(uint8_t* p, uint64_t value) noexcept {
    storeBe32(p, static_cast<uint32_t>(value >> 32));
    storeBe32(p + 4, static_cast<uint32_t>(value));
}

}  // namespace rdma_guard::wire
