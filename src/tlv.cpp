#include "eapfast/tlv.hpp"

namespace eapfast::tlv {

Bytes encode(std::uint16_t type, ByteSpan value, bool mandatory) {
    if ((type & ~type_mask) != 0) {
        throw Error(ErrorCode::invalid_argument,
                    "TLV type does not fit in the 14-bit field");
    }
    if (value.size() > 0xffffU) {
        throw Error(ErrorCode::invalid_argument,
                    "TLV value exceeds the 16-bit length field");
    }

    Bytes output;
    output.reserve(4 + value.size());
    const std::uint16_t header =
        static_cast<std::uint16_t>((mandatory ? mandatory_mask : 0U) | type);
    append_u16_be(output, header);
    append_u16_be(output, static_cast<std::uint16_t>(value.size()));
    if (!value.empty()) {
        output.insert(output.end(), value.data(), value.data() + value.size());
    }
    return output;
}

std::vector<Tlv> parse(ByteSpan data,
                       const std::set<std::uint16_t>& known_types) {
    std::vector<Tlv> output;
    std::size_t offset = 0;

    while (offset < data.size()) {
        if (data.size() - offset < 4) {
            throw Error(ErrorCode::malformed_tlv,
                        "TLV header is truncated");
        }

        const std::uint16_t header =
            static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(data.data()[offset]) << 8U) |
                data.data()[offset + 1]);
        const std::uint16_t length =
            static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(data.data()[offset + 2]) << 8U) |
                data.data()[offset + 3]);

        if ((header & reserved_mask) != 0) {
            throw Error(ErrorCode::reserved_bit_set,
                        "reserved TLV bit must be zero");
        }
        if (length > data.size() - offset - 4) {
            throw Error(ErrorCode::malformed_tlv,
                        "TLV value is truncated");
        }

        Tlv value;
        value.type = static_cast<std::uint16_t>(header & type_mask);
        value.mandatory = (header & mandatory_mask) != 0;
        value.reserved = false;
        value.value.assign(data.data() + offset + 4,
                           data.data() + offset + 4 + length);

        if (value.mandatory && known_types.count(value.type) == 0) {
            throw Error(ErrorCode::unknown_mandatory_tlv,
                        "unknown mandatory TLV type " +
                            std::to_string(value.type));
        }

        output.push_back(std::move(value));
        offset += 4 + length;
    }
    return output;
}

bool contains_type(const std::vector<Tlv>& values, std::uint16_t type) {
    for (const auto& value : values) {
        if (value.type == type) {
            return true;
        }
    }
    return false;
}

Bytes encode_pac_attribute(std::uint16_t type, ByteSpan value) {
    if (value.size() > 0xffffU) {
        throw Error(ErrorCode::invalid_argument,
                    "PAC attribute exceeds the 16-bit length field");
    }
    Bytes output;
    output.reserve(4 + value.size());
    append_u16_be(output, type);
    append_u16_be(output, static_cast<std::uint16_t>(value.size()));
    if (!value.empty()) {
        output.insert(output.end(), value.data(), value.data() + value.size());
    }
    return output;
}

std::vector<PacAttribute> parse_pac_attributes(ByteSpan data) {
    std::vector<PacAttribute> output;
    std::size_t offset = 0;

    while (offset < data.size()) {
        if (data.size() - offset < 4) {
            throw Error(ErrorCode::malformed_tlv,
                        "PAC attribute header is truncated");
        }

        const std::uint16_t type =
            static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(data.data()[offset]) << 8U) |
                data.data()[offset + 1]);
        const std::uint16_t length =
            static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(data.data()[offset + 2]) << 8U) |
                data.data()[offset + 3]);
        if (length > data.size() - offset - 4) {
            throw Error(ErrorCode::malformed_tlv,
                        "PAC attribute value is truncated");
        }

        PacAttribute attribute;
        attribute.type = type;
        attribute.value.assign(data.data() + offset + 4,
                               data.data() + offset + 4 + length);
        output.push_back(std::move(attribute));
        offset += 4 + length;
    }
    return output;
}

}  // namespace eapfast::tlv
