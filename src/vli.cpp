#include "xz_audit/vli.hpp"

namespace xz_audit {

VliStatus decode_vli(const std::uint8_t *p, std::size_t avail,
                     std::uint64_t &value, std::size_t &bytes_read) {
    std::uint64_t result = 0;

    for (std::size_t i = 0; i < kVliMaxBytes; ++i) {
        if (i >= avail) {
            return VliStatus::Truncated;
        }

        const std::uint8_t byte = p[i];
        const std::uint64_t payload = static_cast<std::uint64_t>(byte & 0x7Fu);

        // The ninth byte contributes at bits 56..62; no shift can reach bit 63
        // with the 7-bit payload, so the accumulation itself cannot wrap for a
        // well-formed 9-byte sequence. Guard explicitly against future edits.
        const unsigned shift = static_cast<unsigned>(7u * i);
        if (shift + 7u > 63u && payload != 0) {
            return VliStatus::Overflow;
        }
        result |= payload << shift;

        if ((byte & 0x80u) == 0) {
            // The most significant group must be non-zero for multi-byte
            // encodings; otherwise the representation is non-minimal.
            if (i > 0 && payload == 0) {
                return VliStatus::NonCanonical;
            }
            if (result > kVliMaxValue) {
                return VliStatus::Overflow;
            }
            value = result;
            bytes_read = i + 1;
            return VliStatus::Ok;
        }
    }

    // All nine bytes advertised continuation: a tenth byte would be required.
    return VliStatus::Overflow;
}

std::size_t vli_encoded_size(std::uint64_t value) {
    if (value > kVliMaxValue) {
        return 0;
    }
    std::size_t size = 1;
    while (value >= 0x80ULL) {
        value >>= 7;
        ++size;
    }
    return size;
}

std::size_t encode_vli(std::uint64_t value, std::uint8_t out[kVliMaxBytes]) {
    const std::size_t size = vli_encoded_size(value);
    if (size == 0) {
        return 0;
    }
    for (std::size_t i = 0; i < size; ++i) {
        std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7Fu);
        value >>= 7;
        if (i + 1 < size) {
            byte |= 0x80u;
        }
        out[i] = byte;
    }
    return size;
}

} // namespace xz_audit
