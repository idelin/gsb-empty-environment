// .xz variable-length integer (VLI) codec: little-endian base-128 with seven
// payload bits per byte, 1..9 bytes, values limited to 63 bits (2^63-1).
// Non-minimal (non-canonical) encodings are rejected by the decoder.
#pragma once

#include <cstddef>
#include <cstdint>

namespace xz_audit {

constexpr std::size_t kVliMaxBytes = 9;
constexpr std::uint64_t kVliMaxValue = (std::uint64_t{1} << 63) - 1;

enum class VliStatus {
    Ok = 0,
    Truncated,     // Input ended before the terminating byte
    Overflow,      // More than 9 bytes / value would exceed 63 bits
    NonCanonical,  // Trailing zero high-order group (non-minimal encoding)
};

// Decode a VLI from [p, p+avail). On success returns Ok and sets `value` and
// `bytes_read` (1..9). On failure the outputs are unchanged.
VliStatus decode_vli(const std::uint8_t *p, std::size_t avail,
                     std::uint64_t &value, std::size_t &bytes_read);

// Encode `value` canonically into `out`, which must hold at least 9 bytes.
// Returns the number of bytes written, or 0 if value > kVliMaxValue.
std::size_t encode_vli(std::uint64_t value, std::uint8_t out[kVliMaxBytes]);

// Number of bytes the canonical encoding of `value` occupies (1..9), or 0
// when value is outside the VLI range.
std::size_t vli_encoded_size(std::uint64_t value);

} // namespace xz_audit
