#include "pace/pace.hpp"

#include <limits>

namespace pace {
namespace der {

namespace {

// Read a DER tag from `data[pos..]`.  Returns the encoded tag octets and
// advances pos.  Enforces the high-tag-number form and minimal encoding.
PaceError read_tag(const std::uint8_t* data, std::size_t size,
                   std::size_t& pos, Bytes& tag) {
    if (pos >= size) {
        return PaceError::DerTruncated;
    }
    std::uint8_t first = data[pos++];
    tag.clear();
    tag.push_back(first);

    if ((first & 0x1F) != 0x1F) {
        return PaceError::Ok;  // single-byte tag
    }

    // High tag number: base-128 continuation bytes.
    std::uint64_t number = 0;
    bool first_group = true;
    std::size_t group_count = 0;
    while (true) {
        if (pos >= size) {
            return PaceError::DerTruncated;
        }
        std::uint8_t octet = data[pos++];
        tag.push_back(octet);
        ++group_count;

        if (first_group && (octet & 0x7F) == 0x00 && (octet & 0x80) != 0) {
            return PaceError::DerNonMinimalLength;  // leading zero group
        }
        first_group = false;

        number = (number << 7) | static_cast<std::uint64_t>(octet & 0x7F);
        if (number > std::numeric_limits<std::uint32_t>::max()) {
            return PaceError::DerLengthOverflow;
        }

        if ((octet & 0x80) == 0) {
            break;  // final tag byte
        }
        if (group_count > 5) {
            return PaceError::DerLengthOverflow;
        }
    }
    return PaceError::Ok;
}

// Read a DER length at `data[pos..]`, advancing pos.  Strict DER: no
// indefinite form, minimal number of length octets, no overflow.
PaceError read_length(const std::uint8_t* data, std::size_t size,
                      std::size_t& pos, std::size_t& length) {
    if (pos >= size) {
        return PaceError::DerTruncated;
    }
    std::uint8_t first = data[pos++];

    if (first < 0x80) {
        length = first;
        return PaceError::Ok;
    }
    if (first == 0x80) {
        return PaceError::DerIndefiniteLength;
    }

    std::size_t octet_count = static_cast<std::size_t>(first & 0x7F);
    if (octet_count == 0 || octet_count > sizeof(std::size_t)) {
        return PaceError::DerLengthOverflow;
    }
    if (pos + octet_count > size) {
        return PaceError::DerTruncated;
    }
    if (data[pos] == 0x00) {
        return PaceError::DerNonMinimalLength;  // leading length zero
    }

    std::uint64_t value = 0;
    for (std::size_t i = 0; i < octet_count; ++i) {
        value = (value << 8) | data[pos++];
        if (value > std::numeric_limits<std::size_t>::max()) {
            return PaceError::DerLengthOverflow;
        }
    }
    length = static_cast<std::size_t>(value);
    return PaceError::Ok;
}

}  // namespace

Bytes encode_length(std::size_t length) {
    if (length < 0x80) {
        return Bytes{static_cast<std::uint8_t>(length)};
    }
    Bytes encoded;
    std::uint64_t value = static_cast<std::uint64_t>(length);
    std::uint8_t buffer[8];
    std::size_t count = 0;
    do {
        buffer[count++] = static_cast<std::uint8_t>(value & 0xFF);
        value >>= 8;
    } while (value != 0);
    encoded.push_back(static_cast<std::uint8_t>(0x80 | count));
    for (std::size_t i = count; i > 0; --i) {
        encoded.push_back(buffer[i - 1]);
    }
    return encoded;
}

Bytes encode_tlv(const Bytes& tag, const Bytes& value) {
    Bytes result;
    result.reserve(tag.size() + 4 + value.size());
    result.insert(result.end(), tag.begin(), tag.end());
    Bytes length = encode_length(value.size());
    result.insert(result.end(), length.begin(), length.end());
    result.insert(result.end(), value.begin(), value.end());
    return result;
}

Bytes encode_tlv(std::uint8_t tag_byte, const Bytes& value) {
    return encode_tlv(Bytes{tag_byte}, value);
}

PaceError parse_single_tlv(const Bytes& message, Bytes& tag, Bytes& value) {
    std::size_t pos = 0;
    PaceError error = read_tag(message.data(), message.size(), pos, tag);
    if (error != PaceError::Ok) {
        return error;
    }
    std::size_t length = 0;
    error = read_length(message.data(), message.size(), pos, length);
    if (error != PaceError::Ok) {
        return error;
    }
    if (length > message.size() - pos) {
        return PaceError::DerTruncated;
    }
    value.assign(message.begin() + static_cast<std::ptrdiff_t>(pos),
                 message.begin() + static_cast<std::ptrdiff_t>(pos + length));
    pos += length;
    if (pos != message.size()) {
        return PaceError::DerTrailingBytes;
    }
    return PaceError::Ok;
}

PaceError parse_tlv_list(const Bytes& content,
                         std::vector<std::pair<Bytes, Bytes>>& fields) {
    fields.clear();
    std::size_t pos = 0;
    while (pos < content.size()) {
        Bytes tag;
        PaceError error = read_tag(content.data(), content.size(), pos, tag);
        if (error != PaceError::Ok) {
            return error;
        }
        std::size_t length = 0;
        error = read_length(content.data(), content.size(), pos, length);
        if (error != PaceError::Ok) {
            return error;
        }
        if (length > content.size() - pos) {
            return PaceError::DerTruncated;
        }
        Bytes value;
        value.assign(content.begin() + static_cast<std::ptrdiff_t>(pos),
                     content.begin() +
                         static_cast<std::ptrdiff_t>(pos + length));
        pos += length;
        fields.emplace_back(std::move(tag), std::move(value));
    }
    return PaceError::Ok;
}

const Bytes& tag_dynamic_auth_data() {
    static const Bytes tag{0x7C};
    return tag;
}

const Bytes& tag_object_identifier() {
    static const Bytes tag{0x06};
    return tag;
}

const Bytes& tag_public_key_do() {
    static const Bytes tag{0x7F, 0x49};
    return tag;
}

Bytes context_tag(std::uint8_t context_number) {
    if (context_number > 0x1F) {
        // Our context tags are 0x80..0x86, always single-byte.
        return Bytes{static_cast<std::uint8_t>(0x80 | (context_number & 0x1F))};
    }
    return Bytes{static_cast<std::uint8_t>(0x80 | context_number)};
}

}  // namespace der
}  // namespace pace
