#pragma once

#include <cstddef>
#include <cstdint>

namespace dotnet_audit {
namespace detail {

struct CompressedResult {
    bool valid = false;
    bool canonical = true;
    std::size_t bytes_consumed = 0;
    uint32_t value = 0;
};

// Decodes an ECMA-335 II.23.2 compressed unsigned integer.
//   0xxxxxxx                          -> 1 byte,  7-bit value
//   10xxxxxx xxxxxxxx                 -> 2 bytes, 14-bit value
//   1100xxxx xxxxxxxx xxxxxxxx xxxxxxxx -> 4 bytes, 29-bit value
// The input must contain at least one byte. `remaining` is the number of
// bytes available. Non-canonical encodings (e.g. a 2-byte encoding of a value
// that fits in one byte) are rejected as well as truncated or malformed
// encodings, since malicious metadata can use them to desynchronize parsers.
inline CompressedResult decode_compressed_uint(const uint8_t* data,
                                               std::size_t remaining) {
    CompressedResult result;
    if (data == nullptr || remaining == 0) {
        return result;
    }

    const uint8_t first = data[0];
    if ((first & 0x80u) == 0) {
        result.valid = true;
        result.canonical = true;
        result.bytes_consumed = 1;
        result.value = first;
        return result;
    }

    if ((first & 0xC0u) == 0x80u) {
        if (remaining < 2) {
            return result;
        }
        const uint32_t value =
            (static_cast<uint32_t>(first & 0x3Fu) << 8) |
            static_cast<uint32_t>(data[1]);
        if (value <= 0x7Fu) {
            return result;  // non-canonical: should have used one byte
        }
        result.valid = true;
        result.canonical = true;
        result.bytes_consumed = 2;
        result.value = value;
        return result;
    }

    if ((first & 0xE0u) == 0xC0u) {
        if (remaining < 4) {
            return result;
        }
        const uint32_t value =
            (static_cast<uint32_t>(first & 0x1Fu) << 24) |
            (static_cast<uint32_t>(data[1]) << 16) |
            (static_cast<uint32_t>(data[2]) << 8) |
            static_cast<uint32_t>(data[3]);
        if (value <= 0x3FFFu) {
            return result;  // non-canonical: should have used two bytes
        }
        result.valid = true;
        result.canonical = true;
        result.bytes_consumed = 4;
        result.value = value;
        return result;
    }

    // 0b111xxxxx is never a valid compressed integer prefix.
    return result;
}

}  // namespace detail
}  // namespace dotnet_audit
