#pragma once

#include <cstdint>
#include <cstddef>

#include "amf3/error.hpp"

namespace amf3 {

// Result of decoding an AMF3 U29 (1..4 bytes, 29 significant bits).
struct U29Result {
    bool ok = false;
    std::uint32_t value = 0;  // Raw 29-bit unsigned value (never sign-extended).
    std::size_t length = 0;   // Bytes consumed (1..4).
    ErrorCode error = ErrorCode::Ok;
};

// Decode exactly one U29 from [data, data+size).
//
// Wire rule (AMF3 spec): the high (continuation) bit of the first three bytes
// means "another byte follows"; the fourth byte contributes all 8 bits and its
// high bit is NOT a continuation flag.  Any missing continuation byte is a
// truncation error.  The returned value is masked to 29 bits by construction.
inline U29Result decodeU29(const std::uint8_t* data, std::size_t size) noexcept {
    U29Result result;
    if (data == nullptr || size == 0) {
        result.error = ErrorCode::TruncatedInput;
        return result;
    }

    std::uint32_t value = 0;
    for (int index = 0; index < 4; ++index) {
        if (static_cast<std::size_t>(index) >= size) {
            result.error = ErrorCode::TruncatedInput;
            result.length = static_cast<std::size_t>(index);
            return result;
        }
        const std::uint8_t byte = data[index];

        if (index < 3) {
            value = (value << 7) | static_cast<std::uint32_t>(byte & 0x7Fu);
            if ((byte & 0x80u) == 0) {
                result.ok = true;
                result.value = value;
                result.length = static_cast<std::size_t>(index + 1);
                return result;
            }
        } else {
            // Fourth byte: all eight bits are significant.
            value = (value << 8) | static_cast<std::uint32_t>(byte);
            result.ok = true;
            result.value = value & 0x1FFFFFFFu;
            result.length = 4;
            return result;
        }
    }

    // Unreachable: the loop always returns on the fourth byte.
    result.error = ErrorCode::InternalError;
    return result;
}

// Interpret a raw U29 value carrying the AMF3 Integer marker as a signed
// 29-bit two's-complement integer.  Bit 28 is the sign bit; no wrong-width
// sign extension is performed.
inline std::int32_t signExtendS29(std::uint32_t raw) noexcept {
    std::int64_t extended = static_cast<std::int64_t>(raw & 0x1FFFFFFFu);
    if ((raw & 0x10000000u) != 0) {
        extended -= (1LL << 29);
    }
    return static_cast<std::int32_t>(extended);
}

// Minimal canonical U29 encoder (used by the test writer and the library
// encoder).  Emits the shortest form.
inline std::size_t encodeU29(std::uint32_t value, std::uint8_t out[4]) noexcept {
    value &= 0x1FFFFFFFu;
    if (value < 0x80u) {
        out[0] = static_cast<std::uint8_t>(value);
        return 1;
    }
    if (value < 0x4000u) {
        out[0] = static_cast<std::uint8_t>(((value >> 7) & 0x7Fu) | 0x80u);
        out[1] = static_cast<std::uint8_t>(value & 0x7Fu);
        return 2;
    }
    if (value < 0x200000u) {
        out[0] = static_cast<std::uint8_t>(((value >> 14) & 0x7Fu) | 0x80u);
        out[1] = static_cast<std::uint8_t>(((value >> 7) & 0x7Fu) | 0x80u);
        out[2] = static_cast<std::uint8_t>(value & 0x7Fu);
        return 3;
    }
    out[0] = static_cast<std::uint8_t>(((value >> 22) & 0x7Fu) | 0x80u);
    out[1] = static_cast<std::uint8_t>(((value >> 15) & 0x7Fu) | 0x80u);
    out[2] = static_cast<std::uint8_t>(((value >> 8) & 0x7Fu) | 0x80u);
    out[3] = static_cast<std::uint8_t>(value & 0xFFu);
    return 4;
}

}  // namespace amf3
