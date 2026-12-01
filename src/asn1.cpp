#include "peauth/asn1.hpp"

#include <cstdint>
#include <limits>

namespace peauth::asn1 {

bool parseTlv(const std::uint8_t* buffer, std::size_t buffer_size,
              std::size_t position, TlvView& out) noexcept {
    if (buffer == nullptr || position >= buffer_size) {
        return false;
    }

    const std::uint8_t tag_byte = buffer[position];
    std::size_t cursor = position + 1;

    TlvView tlv;
    tlv.tag = tag_byte;
    tlv.constructed = (tag_byte & 0x20u) != 0;
    tlv.offset = position;

    std::uint32_t tag_number = static_cast<std::uint32_t>(tag_byte & 0x1fu);
    if (tag_number == 0x1fu) {
        // High-tag-number form: base-128 sequence with continuation bits.
        std::uint32_t decoded = 0;
        bool seen_octet = false;
        while (cursor < buffer_size) {
            const std::uint8_t octet = buffer[cursor++];
            if (decoded > (std::numeric_limits<std::uint32_t>::max() >> 7)) {
                return false;
            }
            decoded = (decoded << 7) | static_cast<std::uint32_t>(octet & 0x7fu);
            seen_octet = true;
            if ((octet & 0x80u) == 0) {
                break;
            }
        }
        if (!seen_octet) {
            return false;
        }
        tag_number = decoded;
    }
    tlv.tag_number = tag_number;

    if (cursor >= buffer_size) {
        return false;
    }

    const std::uint8_t first_length_byte = buffer[cursor++];
    std::size_t content_length = 0;

    if ((first_length_byte & 0x80u) == 0) {
        content_length = static_cast<std::size_t>(first_length_byte);
    } else {
        const unsigned int length_octet_count =
            static_cast<unsigned int>(first_length_byte & 0x7fu);
        if (length_octet_count == 0 || length_octet_count > 8u) {
            return false;  // indefinite length or unsupported/absurd size
        }
        if (cursor + length_octet_count > buffer_size) {
            return false;
        }
        if (buffer[cursor] == 0) {
            return false;  // non-minimal length encoding
        }
        for (unsigned int i = 0; i < length_octet_count; ++i) {
            if (content_length > (std::numeric_limits<std::size_t>::max() >> 8)) {
                return false;
            }
            content_length = (content_length << 8) |
                             static_cast<std::size_t>(buffer[cursor + i]);
        }
        cursor += length_octet_count;
    }

    if (content_length > buffer_size - cursor) {
        return false;
    }

    tlv.content_offset = cursor;
    tlv.content_length = content_length;
    tlv.header_length = cursor - position;
    tlv.total_length = tlv.header_length + content_length;
    out = tlv;
    return true;
}

std::string decodeOid(const std::uint8_t* content, std::size_t length) {
    if (content == nullptr || length == 0) {
        return {};
    }

    std::string result;
    const unsigned int first_component = static_cast<unsigned int>(content[0]);
    result += std::to_string(first_component / 40u);
    result.push_back('.');
    result += std::to_string(first_component % 40u);

    std::uint64_t value = 0;
    for (std::size_t i = 1; i < length; ++i) {
        const std::uint8_t octet = content[i];
        if (value > (std::numeric_limits<std::uint64_t>::max() >> 7)) {
            return {};
        }
        value = (value << 7) | static_cast<std::uint64_t>(octet & 0x7fu);
        if ((octet & 0x80u) == 0) {
            result.push_back('.');
            result += std::to_string(value);
            value = 0;
        }
    }
    return result;
}

}  // namespace peauth::asn1
