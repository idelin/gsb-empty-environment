// SPDX-License-Identifier: MIT
//
// 7-Zip REAL_UINT64 (a.k.a. encoded UINT64) variable-length codec.
//
// Wire scheme (see DOC/7zFormat.txt):
//
//   First byte (binary)   Extra bytes   Decoded value
//   0xxxxxxx             none          first & 0x7F
//   10xxxxxx             y[1]          (xxxxxx << 8)  | y[0]
//   110xxxxx             y[2]          (xxxxx  << 16) | big-endian y[2]
//   ...
//   1111110x             y[6]          (x      << 48) | big-endian y[6]
//   11111110             y[7]          big-endian y[7]
//   11111111             y[8]          big-endian y[8] (full uint64)
//
// The number of extra bytes equals the number of leading 1-bits in the
// first byte (0..8).  Encodings that are not the shortest possible form
// for their value are reported as non-canonical.

#pragma once

#include <cstddef>
#include <cstdint>

namespace szguard {

struct RealU64Decode {
    enum class Status {
        Ok,           // Decoded (and canonical when strict checking enabled)
        Truncated,    // Declared extra bytes are missing from the buffer
        NonCanonical  // Decoded, but the encoding is not minimal
    };

    Status status = Status::Ok;
    uint64_t value = 0;
    size_t length = 0;       // Total wire length consumed (1..9)
    int leadingOnes = 0;    // Leading 1-bits of the first byte (0..8)
};

// Decode one REAL_UINT64 from [data, data+len).  On Truncated the returned
// length is best-effort (the available prefix length).  When
// enforceCanonical is true, redundant/non-minimal encodings produce
// Status::NonCanonical while value/length remain valid.
inline RealU64Decode decodeRealU64(const uint8_t* data, size_t len,
                                   bool enforceCanonical = true) {
    RealU64Decode result;
    if (data == nullptr || len == 0) {
        result.status = RealU64Decode::Status::Truncated;
        return result;
    }

    const uint8_t first = data[0];
    int leadingOnes = 0;
    while (leadingOnes < 8 &&
           (first & static_cast<uint8_t>(0x80u >> leadingOnes)) != 0) {
        ++leadingOnes;
    }
    result.leadingOnes = leadingOnes;

    const size_t extraBytes = static_cast<size_t>(leadingOnes);
    if (len < 1 + extraBytes) {
        result.status = RealU64Decode::Status::Truncated;
        result.length = len;
        return result;
    }

    uint64_t value = 0;
    if (leadingOnes == 0) {
        // 0xxxxxxx: the whole first byte is the value (0..127).
        value = static_cast<uint64_t>(first);
    } else {
        // Payload bits carried by the first byte after the unary prefix.
        // For k leading ones the prefix occupies k ones plus one zero
        // (k < 8); k == 8 (first == 0xFF) carries no payload bits.
        uint64_t payload = 0;
        if (leadingOnes < 8) {
            const unsigned payloadBits =
                static_cast<unsigned>(7 - leadingOnes);  // 6..0
            const uint32_t mask = (1u << payloadBits) - 1u;
            payload = static_cast<uint64_t>(first & mask);
        }
        value = payload;
        for (int i = 0; i < leadingOnes; ++i) {
            value = (value << 8) | static_cast<uint64_t>(data[1 + i]);
        }
    }

    result.value = value;
    result.length = 1 + extraBytes;

    if (enforceCanonical) {
        bool canonical = true;
        if (leadingOnes >= 1) {
            // Smallest value that requires this prefix level:
            //   k == 1 -> values >= 2^7  (the one-byte form ends at 127)
            //   k >= 2 -> values >= 2^(7*k)
            uint64_t minimumValue;
            if (leadingOnes == 1) {
                minimumValue = 128ULL;
            } else {
                minimumValue = 1ULL << (7 * leadingOnes);  // shift <= 56
            }
            if (value < minimumValue) {
                canonical = false;
            }
        }
        if (!canonical) {
            result.status = RealU64Decode::Status::NonCanonical;
        }
    }
    return result;
}

// Canonical encoder.  Writes the minimal-length encoding of value into
// out (capacity must be at least 9 bytes) and returns the number of bytes
// written (1..9).
inline size_t encodeRealU64(uint64_t value, uint8_t out[9]) {
    if (value < 0x80ULL) {
        out[0] = static_cast<uint8_t>(value);
        return 1;
    }

    int bitLength = 0;
    for (uint64_t v = value; v != 0; v >>= 1) {
        ++bitLength;
    }

    // Choose the smallest prefix level k (1..8) whose capacity covers the
    // value.  Levels k=1..7 carry (7 + 7*k) value bits; the k=8 form
    // (first byte 0xFF) carries the full 64 bits in its eight extra bytes.
    int k = 1;
    while (k < 8 && 7 + 7 * k < bitLength) {
        ++k;
    }

    if (k == 8) {
        out[0] = 0xFF;  // Eight leading ones, no payload bits.
        for (int i = 0; i < 8; ++i) {
            out[1 + i] =
                static_cast<uint8_t>((value >> (8 * (7 - i))) & 0xFFULL);
        }
        return 9;
    }

    const unsigned payloadBits = static_cast<unsigned>(7 - k);  // 6..0
    const uint64_t payloadMask = (1ULL << payloadBits) - 1ULL;
    const uint64_t payload = (value >> (8 * k)) & payloadMask;
    const uint8_t prefix =
        static_cast<uint8_t>((0xFFu << (8 - k)) & 0xFFu);  // k ones, rest 0
    out[0] = static_cast<uint8_t>(prefix | static_cast<uint8_t>(payload));
    for (int i = 0; i < k; ++i) {
        out[1 + i] =
            static_cast<uint8_t>((value >> (8 * (k - 1 - i))) & 0xFFULL);
    }
    return static_cast<size_t>(1 + k);
}

}  // namespace szguard
