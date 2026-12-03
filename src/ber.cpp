#include "dlms/auth/ber.hpp"

#include <algorithm>

namespace dlms {
namespace auth {

Result<BerElement> parse_ber_element(const Bytes& input, std::size_t offset,
                                     const BerPolicy& policy) {
    if (offset >= input.size()) {
        return Result<BerElement>::failure(
            ErrorCode::TruncatedData, "BER element offset is outside the input");
    }

    const std::uint8_t tag = input[offset];
    if (tag == 0 || ((tag & 0x1F) == 0x1F && policy.reject_high_tag_numbers)) {
        return Result<BerElement>::failure(
            ErrorCode::InvalidBerTag, "Unsupported or invalid BER tag");
    }

    const std::size_t length_offset = offset + 1;
    if (length_offset >= input.size()) {
        return Result<BerElement>::failure(
            ErrorCode::TruncatedData, "BER length field is truncated");
    }

    const std::uint8_t first_length = input[length_offset];
    std::size_t value_length = 0;
    std::size_t header_length = 2;

    if (first_length < 0x80) {
        value_length = first_length;
    } else {
        const std::size_t length_octets =
            static_cast<std::size_t>(first_length & 0x7F);
        if (length_octets == 0 && policy.reject_indefinite_length) {
            return Result<BerElement>::failure(
                ErrorCode::MalformedBer, "Indefinite BER lengths are not allowed");
        }
        if (length_octets == 0 || length_octets > policy.maximum_length_octets) {
            return Result<BerElement>::failure(
                ErrorCode::MalformedBer, "BER length uses too many octets");
        }
        if (length_offset + length_octets >= input.size()) {
            return Result<BerElement>::failure(
                ErrorCode::TruncatedData, "BER long-form length is truncated");
        }
        if (policy.reject_noncanonical_length &&
            input[length_offset + 1] == 0) {
            return Result<BerElement>::failure(
                ErrorCode::NonCanonicalBerLength,
                "BER long-form length must not contain leading zero octets");
        }

        for (std::size_t i = 0; i < length_octets; ++i) {
            const std::uint8_t byte = input[length_offset + 1 + i];
            if (value_length > (SIZE_MAX >> 8)) {
                return Result<BerElement>::failure(
                    ErrorCode::MalformedBer, "BER length overflows size_t");
            }
            value_length = (value_length << 8) | byte;
        }
        if (policy.reject_noncanonical_length && value_length < 128) {
            return Result<BerElement>::failure(
                ErrorCode::NonCanonicalBerLength,
                "BER long-form length is used for a short value");
        }
        header_length += length_octets;
    }

    const std::size_t value_begin = offset + header_length;
    if (value_begin > input.size() || value_length > input.size() - value_begin) {
        return Result<BerElement>::failure(
            ErrorCode::TruncatedData, "BER value extends beyond the input");
    }

    BerElement element;
    element.tag = tag;
    element.offset = offset;
    element.total_length = header_length + value_length;
    element.value.assign(input.begin() + static_cast<std::ptrdiff_t>(value_begin),
                         input.begin() + static_cast<std::ptrdiff_t>(value_begin + value_length));
    return Result<BerElement>::success(std::move(element));
}

Result<BerElement> parse_ber_element(const Bytes& input) {
    return parse_ber_element(input, 0, BerPolicy{});
}

Result<BerElement> parse_ber_element_at(const Bytes& input, std::size_t offset) {
    return parse_ber_element(input, offset, BerPolicy{});
}

Result<std::vector<BerElement>> parse_ber_children(const Bytes& content,
                                                   const BerPolicy& policy) {
    std::vector<BerElement> children;
    std::size_t offset = 0;
    while (offset < content.size()) {
        auto parsed = parse_ber_element(content, offset, policy);
        if (!parsed) {
            return Result<std::vector<BerElement>>::failure(
                parsed.status.code, parsed.status.message);
        }
        if (parsed->total_length == 0) {
            return Result<std::vector<BerElement>>::failure(
                ErrorCode::InternalError, "Zero-length BER element");
        }
        children.push_back(std::move(parsed.value));
        offset += children.back().total_length;
    }
    return Result<std::vector<BerElement>>::success(std::move(children));
}

Result<std::vector<BerElement>> parse_ber_children(const Bytes& content) {
    return parse_ber_children(content, BerPolicy{});
}

Result<Oid> decode_oid_content(const Bytes& content) {
    if (content.empty()) {
        return Result<Oid>::failure(ErrorCode::InvalidOid, "OID content is empty");
    }

    std::vector<std::uint64_t> components;
    std::uint64_t component = 0;
    std::size_t component_count = 0;
    bool at_component_start = true;

    for (std::size_t i = 0; i < content.size(); ++i) {
        const std::uint8_t byte = content[i];
        if (at_component_start && byte == 0x80) {
            return Result<Oid>::failure(
                ErrorCode::NonCanonicalBerLength,
                "OID subidentifier has a non-canonical leading 0x80 octet");
        }
        at_component_start = false;

        if (component > (UINT32_MAX >> 7)) {
            return Result<Oid>::failure(
                ErrorCode::InvalidOid, "OID subidentifier overflows 32 bits");
        }
        component = (component << 7) | static_cast<std::uint64_t>(byte & 0x7F);
        if (component > UINT32_MAX) {
            return Result<Oid>::failure(
                ErrorCode::InvalidOid, "OID subidentifier overflows 32 bits");
        }

        if ((byte & 0x80) == 0) {
            components.push_back(component);
            component = 0;
            component_count = 0;
            at_component_start = true;
        } else {
            ++component_count;
            if (component_count > 5) {
                return Result<Oid>::failure(
                    ErrorCode::InvalidOid, "OID subidentifier is unreasonably long");
            }
        }
    }

    if (!at_component_start) {
        return Result<Oid>::failure(
            ErrorCode::InvalidOid, "OID ends in the middle of a subidentifier");
    }
    if (components.empty()) {
        return Result<Oid>::failure(ErrorCode::InvalidOid, "OID has no arcs");
    }

    Oid oid;
    const std::uint64_t first = components.front();
    if (first < 40) {
        oid.arcs.push_back(0);
        oid.arcs.push_back(static_cast<std::uint32_t>(first));
    } else if (first < 80) {
        oid.arcs.push_back(1);
        oid.arcs.push_back(static_cast<std::uint32_t>(first - 40));
    } else {
        oid.arcs.push_back(2);
        oid.arcs.push_back(static_cast<std::uint32_t>(first - 80));
    }

    for (std::size_t i = 1; i < components.size(); ++i) {
        oid.arcs.push_back(static_cast<std::uint32_t>(components[i]));
    }
    return Result<Oid>::success(std::move(oid));
}

static Bytes encode_base128(std::uint64_t value) {
    Bytes output;
    output.push_back(static_cast<std::uint8_t>(value & 0x7F));
    value >>= 7;
    while (value != 0) {
        output.push_back(static_cast<std::uint8_t>(0x80 | (value & 0x7F)));
        value >>= 7;
    }
    std::reverse(output.begin(), output.end());
    return output;
}

Bytes encode_oid_content(const Oid& oid) {
    if (oid.arcs.size() < 2) {
        return {};
    }
    if (oid.arcs[0] > 2 || oid.arcs[1] > 39) {
        return {};
    }

    const std::uint64_t first =
        static_cast<std::uint64_t>(oid.arcs[0]) * 40ULL + oid.arcs[1];
    Bytes output = encode_base128(first);
    for (std::size_t i = 2; i < oid.arcs.size(); ++i) {
        Bytes encoded = encode_base128(oid.arcs[i]);
        output.insert(output.end(), encoded.begin(), encoded.end());
    }
    return output;
}

Bytes encode_length(std::size_t length) {
    if (length < 0x80) {
        return Bytes{static_cast<std::uint8_t>(length)};
    }

    Bytes encoded;
    while (length != 0) {
        encoded.push_back(static_cast<std::uint8_t>(length & 0xFF));
        length >>= 8;
    }
    std::reverse(encoded.begin(), encoded.end());

    Bytes output;
    output.push_back(static_cast<std::uint8_t>(0x80 | encoded.size()));
    output.insert(output.end(), encoded.begin(), encoded.end());
    return output;
}

Bytes encode_tlv(std::uint8_t tag, const Bytes& value) {
    Bytes output;
    output.push_back(tag);
    Bytes length = encode_length(value.size());
    output.insert(output.end(), length.begin(), length.end());
    output.insert(output.end(), value.begin(), value.end());
    return output;
}

Bytes encode_tlv(std::uint8_t tag, const Oid& value) {
    return encode_tlv(tag, encode_oid_content(value));
}

std::uint32_t read_u32_be(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

Bytes write_u32_be(std::uint32_t value) {
    return Bytes{
        static_cast<std::uint8_t>((value >> 24) & 0xFF),
        static_cast<std::uint8_t>((value >> 16) & 0xFF),
        static_cast<std::uint8_t>((value >> 8) & 0xFF),
        static_cast<std::uint8_t>(value & 0xFF),
    };
}

}  // namespace auth
}  // namespace dlms
