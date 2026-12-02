#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace gre {

enum class GreError {
    kOk = 0,
    kTruncated,
    kBadVersion,
    kReservedBitsSet,
    kBadChecksum
};

inline const char* to_string(GreError e) noexcept {
    switch (e) {
        case GreError::kOk: return "ok";
        case GreError::kTruncated: return "truncated packet";
        case GreError::kBadVersion: return "GRE version is not 0";
        case GreError::kReservedBitsSet: return "forbidden reserved/flag bits set";
        case GreError::kBadChecksum: return "GRE checksum mismatch";
    }
    return "unknown";
}

constexpr std::uint16_t kFlagChecksum = 0x8000u;
constexpr std::uint16_t kFlagKey      = 0x2000u;
constexpr std::uint16_t kFlagSequence = 0x1000u;
constexpr std::uint16_t kVersionMask  = 0x0007u;
constexpr std::uint16_t kAllowedMask  = kFlagChecksum | kFlagKey | kFlagSequence;

constexpr std::size_t kBaseHeaderLength    = 4;
constexpr std::size_t kChecksumBlockLength = 4;
constexpr std::size_t kKeyLength           = 4;
constexpr std::size_t kSequenceLength      = 4;

struct GreHeader {
    bool checksum_present = false;
    bool key_present = false;
    bool sequence_present = false;
    std::uint32_t key = 0;
    std::uint32_t sequence = 0;
    std::uint16_t checksum = 0;
    std::uint16_t protocol_type = 0;

    std::uint16_t flags() const noexcept {
        std::uint16_t f = 0;
        if (checksum_present) f |= kFlagChecksum;
        if (key_present)      f |= kFlagKey;
        if (sequence_present) f |= kFlagSequence;
        return f;
    }

    std::size_t header_length() const noexcept {
        std::size_t len = kBaseHeaderLength;
        if (checksum_present) len += kChecksumBlockLength;
        if (key_present)      len += kKeyLength;
        if (sequence_present) len += kSequenceLength;
        return len;
    }
};

namespace detail {

inline std::uint16_t load_be16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(p[0]) << 8 | static_cast<std::uint16_t>(p[1]));
}

inline void store_be16(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v >> 8);
    p[1] = static_cast<std::uint8_t>(v & 0xFFu);
}

inline std::uint32_t load_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline void store_be32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v >> 24);
    p[1] = static_cast<std::uint8_t>(v >> 16);
    p[2] = static_cast<std::uint8_t>(v >> 8);
    p[3] = static_cast<std::uint8_t>(v & 0xFFu);
}

}  // namespace detail

// RFC 2784 section 4.1: 16-bit one's complement of the one's complement
// sum of the whole GRE packet (checksum field treated as zero). A trailing
// odd byte is padded with a zero byte for the sum.
inline std::uint16_t compute_checksum(const std::uint8_t* data, std::size_t length) noexcept {
    std::uint32_t sum = 0;
    std::size_t i = 0;
    for (; i + 2 <= length; i += 2) {
        sum += detail::load_be16(data + i);
    }
    if (i < length) {
        sum += static_cast<std::uint32_t>(data[i]) << 8;
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return static_cast<std::uint16_t>(~sum & 0xFFFFu);
}

inline std::uint16_t compute_checksum(const std::vector<std::uint8_t>& packet) noexcept {
    return compute_checksum(packet.data(), packet.size());
}

// RFC 2784: a valid one's complement checksum sums (with end-around carries)
// to the 16-bit all-ones value.
inline bool verify_checksum(const std::uint8_t* data, std::size_t length) noexcept {
    std::uint32_t sum = 0;
    std::size_t i = 0;
    for (; i + 2 <= length; i += 2) {
        sum += detail::load_be16(data + i);
    }
    if (i < length) {
        sum += static_cast<std::uint32_t>(data[i]) << 8;
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return static_cast<std::uint16_t>(sum) == 0xFFFFu;
}

inline bool verify_checksum(const std::vector<std::uint8_t>& packet) noexcept {
    return verify_checksum(packet.data(), packet.size());
}

// Builds a complete GRE packet (header + payload). When the C flag is set
// the whole-packet checksum is computed and written automatically.
inline std::vector<std::uint8_t> encode(const GreHeader& header,
                                        const std::uint8_t* payload,
                                        std::size_t payload_length) {
    const std::size_t total = header.header_length() + payload_length;
    std::vector<std::uint8_t> packet(total, 0);

    detail::store_be16(packet.data(), header.flags());
    detail::store_be16(packet.data() + 2, header.protocol_type);

    std::size_t offset = kBaseHeaderLength;
    if (header.checksum_present) {
        // Checksum field stays zero until computed; Reserved1 is always zero.
        offset += kChecksumBlockLength;
    }
    if (header.key_present) {
        detail::store_be32(packet.data() + offset, header.key);
        offset += kKeyLength;
    }
    if (header.sequence_present) {
        detail::store_be32(packet.data() + offset, header.sequence);
        offset += kSequenceLength;
    }
    if (payload_length > 0) {
        std::memcpy(packet.data() + offset, payload, payload_length);
    }

    if (header.checksum_present) {
        const std::uint16_t cksum = compute_checksum(packet.data(), packet.size());
        detail::store_be16(packet.data() + kBaseHeaderLength, cksum);
    }
    return packet;
}

inline std::vector<std::uint8_t> encode(const GreHeader& header,
                                        const std::vector<std::uint8_t>& payload) {
    return encode(header, payload.data(), payload.size());
}

struct DecodeResult {
    GreError error = GreError::kOk;
    GreHeader header{};
    const std::uint8_t* payload = nullptr;
    std::size_t payload_length = 0;

    explicit operator bool() const noexcept { return error == GreError::kOk; }
};

// Strictly validates and parses one GRE packet. The result points into the
// caller-owned buffer; the buffer must outlive any use of the result.
inline DecodeResult decode(const std::uint8_t* data, std::size_t length) noexcept {
    DecodeResult result;
    if (data == nullptr || length < kBaseHeaderLength) {
        result.error = GreError::kTruncated;
        return result;
    }

    const std::uint16_t flags_version = detail::load_be16(data);
    if ((flags_version & kVersionMask) != 0) {
        result.error = GreError::kBadVersion;
        return result;
    }
    // RFC 2784: bits 5-12 and 15? -> only C/K/S may be set; version must be 0.
    if ((flags_version & ~kAllowedMask) != 0) {
        result.error = GreError::kReservedBitsSet;
        return result;
    }

    result.header.checksum_present = (flags_version & kFlagChecksum) != 0;
    result.header.key_present      = (flags_version & kFlagKey) != 0;
    result.header.sequence_present = (flags_version & kFlagSequence) != 0;
    result.header.protocol_type    = detail::load_be16(data + 2);

    std::size_t offset = kBaseHeaderLength;
    if (result.header.checksum_present) {
        if (length < offset + kChecksumBlockLength) {
            result.error = GreError::kTruncated;
            return result;
        }
        result.header.checksum = detail::load_be16(data + offset);
        // Reserved1 (offset + 2) must be transmitted as zero.
        if (detail::load_be16(data + offset + 2) != 0) {
            result.error = GreError::kReservedBitsSet;
            return result;
        }
        offset += kChecksumBlockLength;
    }
    if (result.header.key_present) {
        if (length < offset + kKeyLength) {
            result.error = GreError::kTruncated;
            return result;
        }
        result.header.key = detail::load_be32(data + offset);
        offset += kKeyLength;
    }
    if (result.header.sequence_present) {
        if (length < offset + kSequenceLength) {
            result.error = GreError::kTruncated;
            return result;
        }
        result.header.sequence = detail::load_be32(data + offset);
        offset += kSequenceLength;
    }

    if (length < offset) {
        result.error = GreError::kTruncated;
        return result;
    }

    if (result.header.checksum_present && !verify_checksum(data, length)) {
        result.error = GreError::kBadChecksum;
        return result;
    }

    result.payload = data + offset;
    result.payload_length = length - offset;
    return result;
}

inline DecodeResult decode(const std::vector<std::uint8_t>& packet) noexcept {
    return decode(packet.data(), packet.size());
}

}  // namespace gre
