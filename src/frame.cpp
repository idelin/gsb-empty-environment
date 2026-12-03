#include "eap_aka_prime/frame.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace eapaka {

const Attribute* ParsedFrame::find(Byte type) const {
    for (const Attribute& attribute : attributes) {
        if (attribute.type == type) {
            return &attribute;
        }
    }
    return nullptr;
}

std::vector<const Attribute*> ParsedFrame::find_all(Byte type) const {
    std::vector<const Attribute*> result;
    for (const Attribute& attribute : attributes) {
        if (attribute.type == type) {
            result.push_back(&attribute);
        }
    }
    return result;
}

bool is_known_subtype(Byte subtype) {
    switch (static_cast<AkaSubtype>(subtype)) {
        case AkaSubtype::Challenge:
        case AkaSubtype::Reject:
        case AkaSubtype::SyncFailure:
        case AkaSubtype::Identity:
        case AkaSubtype::Notification:
        case AkaSubtype::ClientError:
            return true;
    }
    return false;
}

std::size_t attribute_wire_length(Byte length_words) {
    return static_cast<std::size_t>(length_words) * 4U;
}

std::size_t padded_attribute_total(std::size_t semantic_value_length) {
    return (2U + semantic_value_length + 3U) / 4U * 4U;
}

Status parse_kdf_input(ByteView attribute_value, Bytes& network_name) {
    if (attribute_value.size < 2) {
        return Status::failure(Error::InvalidKdfInput, "AT_KDF_INPUT is too short");
    }
    const std::uint16_t name_length = load_be16(attribute_value.data);
    if (name_length == 0) {
        return Status::failure(Error::InvalidKdfInput, "network name is empty");
    }
    if (2U + name_length > attribute_value.size) {
        return Status::failure(Error::InvalidKdfInput, "network name length exceeds attribute");
    }
    const std::size_t padding = attribute_value.size - 2U - name_length;
    if (padding > 3 || !all_zero(attribute_value.data + 2U + name_length, padding)) {
        return Status::failure(Error::NonZeroPadding, "AT_KDF_INPUT padding is not zero");
    }
    const std::size_t expected_value_size =
        padded_attribute_total(static_cast<std::size_t>(2) + name_length) - 2U;
    if (attribute_value.size != expected_value_size) {
        return Status::failure(Error::InvalidAttributeLength,
                               "AT_KDF_INPUT length is not four-byte aligned");
    }
    network_name.assign(attribute_value.data + 2,
                        attribute_value.data + 2 + name_length);
    return Status::success();
}

Status parse_kdf_attributes(const ParsedFrame& frame,
                            std::vector<std::uint16_t>& kdfs) {
    kdfs.clear();
    for (const Attribute* attribute : frame.kdfs()) {
        if (attribute->value.size() != 2) {
            return Status::failure(Error::InvalidAttributeLength,
                                   "AT_KDF value must contain one two-byte KDF");
        }
        kdfs.push_back(load_be16(attribute->value.data()));
    }
    return Status::success();
}

namespace {

Status validate_identity_padding(const Attribute& attribute) {
    const Byte* begin = attribute.value.data();
    std::size_t size = attribute.value.size();
    std::size_t semantic_size = size;
    while (semantic_size > 0 && begin[semantic_size - 1] == 0) {
        --semantic_size;
    }
    const std::size_t padding = size - semantic_size;
    if (padding > 3) {
        return Status::failure(Error::NonZeroPadding, "AT_IDENTITY has invalid padding");
    }
    const std::size_t expected_padding =
        (4U - ((2U + semantic_size) % 4U)) % 4U;
    if (padding != expected_padding) {
        return Status::failure(Error::InvalidAttributeLength,
                               "AT_IDENTITY length is not correctly aligned");
    }
    return Status::success();
}

Status validate_known_attribute(const Attribute& attribute) {
    const Byte type = attribute.type;
    const std::size_t value_size = attribute.value.size();

    switch (static_cast<AttributeType>(type)) {
        case AttributeType::Rand:
        case AttributeType::Autn:
        case AttributeType::Mac:
            if (attribute.length_words != 5 || value_size != 18) {
                return Status::failure(Error::InvalidAttributeLength,
                                       "fixed 16-byte attribute has invalid TLV length");
            }
            if (!all_zero(attribute.value.data() + kRandLength, 2)) {
                return Status::failure(Error::NonZeroPadding,
                                        "fixed attribute padding is not zero");
            }
            return Status::success();

        case AttributeType::Auts:
            if (attribute.length_words != 4 || value_size != kAutsLength) {
                return Status::failure(Error::InvalidAttributeLength,
                                       "AT_AUTS must be 14 bytes");
            }
            return Status::success();

        case AttributeType::Kdf:
        case AttributeType::Notification:
        case AttributeType::ClientErrorCode:
            if (attribute.length_words != 1 || value_size != 2) {
                return Status::failure(Error::InvalidAttributeLength,
                                       "two-byte attribute has invalid TLV length");
            }
            return Status::success();

        case AttributeType::KdfInput: {
            Bytes network_name;
            return parse_kdf_input(ByteView{attribute.value}, network_name);
        }

        case AttributeType::Identity:
            return validate_identity_padding(attribute);

        case AttributeType::Res:
            if (attribute.length_words < 2 || attribute.length_words > 5 ||
                value_size < 6 || value_size > 18) {
                return Status::failure(Error::InvalidAttributeLength,
                                       "AT_RES has unsupported length");
            }
            return Status::success();

        default:
            return Status::success();
    }
}

bool is_protected_duplicate_type(Byte type) {
    return type == static_cast<Byte>(AttributeType::Rand) ||
           type == static_cast<Byte>(AttributeType::Autn) ||
           type == static_cast<Byte>(AttributeType::Res) ||
           type == static_cast<Byte>(AttributeType::Auts) ||
           type == static_cast<Byte>(AttributeType::Mac);
}

bool find_mac_location(ByteView frame, std::size_t& value_offset) {
    std::size_t offset = kEapAkaHeaderSize;
    while (offset + 2 <= frame.size) {
        const Byte type = frame.data[offset];
        const Byte length_words = frame.data[offset + 1];
        const std::size_t total = attribute_wire_length(length_words);
        if (total < 4 || offset + total > frame.size) {
            return false;
        }
        if (type == static_cast<Byte>(AttributeType::Mac)) {
            if (total < 2 + kMacLength) {
                return false;
            }
            value_offset = offset + 2;
            return true;
        }
        offset += total;
    }
    return false;
}

}  // namespace

Status decode_frame(ByteView wire, ParsedFrame& frame, const DecodeOptions& options) {
    frame = ParsedFrame{};
    if (wire.size < kEapAkaHeaderSize) {
        return Status::failure(Error::MalformedFrame, "EAP-AKA' frame is shorter than 8 bytes");
    }
    if (wire.size > options.max_frame_bytes) {
        return Status::failure(Error::MalformedFrame, "EAP-AKA' frame exceeds maximum size");
    }
    if (wire.data[4] != kEapAkaPrimeType) {
        return Status::failure(Error::UnsupportedEapType, "EAP Type is not 0x32");
    }

    const std::uint16_t eap_length = load_be16(wire.data + 2);
    if (eap_length < kEapAkaHeaderSize || eap_length != wire.size) {
        return Status::failure(Error::EapLengthMismatch,
                               "EAP Length does not exactly match the buffer");
    }

    const std::uint16_t reserved = load_be16(wire.data + 6);
    if (reserved != 0) {
        return Status::failure(Error::ReservedNonZero, "EAP-AKA' Reserved field is non-zero");
    }

    const Byte subtype = wire.data[5];
    if (options.require_known_subtype && !is_known_subtype(subtype)) {
        return Status::failure(Error::UnsupportedSubtype, "unsupported EAP-AKA' subtype");
    }

    frame.code = wire.data[0];
    frame.identifier = wire.data[1];
    frame.subtype = subtype;
    frame.eap_length = eap_length;
    frame.reserved = reserved;
    frame.wire.assign(wire.data, wire.data + wire.size);

    std::array<bool, 256> seen_protected{};
    std::size_t offset = kEapAkaHeaderSize;
    while (offset < wire.size) {
        if (wire.size - offset < 2) {
            return Status::failure(Error::TruncatedAttribute, "attribute header is truncated");
        }

        Attribute attribute;
        attribute.type = wire.data[offset];
        attribute.length_words = wire.data[offset + 1];
        attribute.offset = offset;
        const std::size_t total = attribute_wire_length(attribute.length_words);
        if (total < 4 || offset + total > wire.size) {
            return Status::failure(Error::TruncatedAttribute,
                                   "attribute TLV extends beyond EAP Length");
        }

        attribute.value.assign(wire.data + offset + 2, wire.data + offset + total);
        if (options.validate_known_padding) {
            Status validation = validate_known_attribute(attribute);
            if (!validation.ok()) {
                return validation;
            }
        }
        if (options.reject_duplicate_protected &&
            is_protected_duplicate_type(attribute.type)) {
            if (seen_protected[attribute.type]) {
                return Status::failure(Error::DuplicateProtectedAttribute,
                                       "protected attribute appears more than once");
            }
            seen_protected[attribute.type] = true;
        }

        frame.attributes.push_back(std::move(attribute));
        offset += total;
    }

    if (offset != frame.eap_length) {
        return Status::failure(Error::EapLengthMismatch, "attribute region length mismatch");
    }
    return Status::success();
}

FrameEncoder::FrameEncoder(Byte code, Byte identifier, AkaSubtype subtype) {
    wire_.reserve(128);
    wire_.push_back(code);
    wire_.push_back(identifier);
    wire_.push_back(0);
    wire_.push_back(0);
    wire_.push_back(kEapAkaPrimeType);
    wire_.push_back(static_cast<Byte>(subtype));
    wire_.push_back(0);
    wire_.push_back(0);
}

FrameEncoder& FrameEncoder::add_attribute(Byte type, ByteView value) {
    const std::size_t total = padded_attribute_total(value.size);
    const Byte length_words = static_cast<Byte>(total / 4U);
    wire_.push_back(type);
    wire_.push_back(length_words);
    wire_.insert(wire_.end(), value.data, value.data + value.size);
    const std::size_t padding = total - 2U - value.size;
    wire_.insert(wire_.end(), padding, 0);
    return *this;
}

FrameEncoder& FrameEncoder::add_u16_attribute(AttributeType type, std::uint16_t value) {
    FixedBytes<2> encoded{};
    store_be16(encoded.data(), value);
    return add_attribute(type, ByteView{encoded});
}

FrameEncoder& FrameEncoder::add_kdf(std::uint16_t kdf) {
    return add_u16_attribute(AttributeType::Kdf, kdf);
}

FrameEncoder& FrameEncoder::add_kdf_input(ByteView network_name) {
    if (network_name.size > 0xffffU) {
        return *this;
    }
    Bytes payload;
    payload.resize(2 + network_name.size);
    store_be16(payload.data(), static_cast<std::uint16_t>(network_name.size));
    std::memcpy(payload.data() + 2, network_name.data, network_name.size);
    return add_attribute(AttributeType::KdfInput, ByteView{payload});
}

FrameEncoder& FrameEncoder::add_kdf_input(const std::string& network_name) {
    return add_kdf_input(ByteView{as_bytes(network_name)});
}

FrameEncoder& FrameEncoder::add_identity(ByteView identity) {
    return add_attribute(AttributeType::Identity, identity);
}

FrameEncoder& FrameEncoder::add_identity(const std::string& identity) {
    return add_identity(ByteView{as_bytes(identity)});
}

FrameEncoder& FrameEncoder::add_mac_placeholder() {
    return add_attribute(AttributeType::Mac, Bytes(kMacLength, 0));
}

Bytes FrameEncoder::finish() {
    store_be16(wire_.data() + 2, static_cast<std::uint16_t>(wire_.size()));
    finished_ = true;
    return wire_;
}

Bytes build_eap_success(Byte identifier) {
    return Bytes{static_cast<Byte>(EapCode::Success), identifier, Byte{0}, Byte{4}};
}

Bytes build_eap_failure(Byte identifier) {
    return Bytes{static_cast<Byte>(EapCode::Failure), identifier, Byte{0}, Byte{4}};
}

Bytes build_sync_failure_frame(Byte identifier, ByteView auts) {
    FrameEncoder encoder(EapCode::Response, identifier, AkaSubtype::SyncFailure);
    encoder.add_attribute(AttributeType::Auts, auts);
    return encoder.finish();
}

Bytes build_reject_frame(Byte identifier) {
    return FrameEncoder(EapCode::Response, identifier, AkaSubtype::Reject).finish();
}

Bytes build_client_error_frame(Byte identifier, std::uint16_t error_code) {
    FrameEncoder encoder(EapCode::Response, identifier, AkaSubtype::ClientError);
    encoder.add_u16_attribute(AttributeType::ClientErrorCode, error_code);
    return encoder.finish();
}

Bytes build_notification_frame(Byte identifier, std::uint16_t notification_code,
                               bool request) {
    FrameEncoder encoder(request ? EapCode::Request : EapCode::Response,
                         identifier, AkaSubtype::Notification);
    encoder.add_u16_attribute(AttributeType::Notification, notification_code);
    return encoder.finish();
}

Status patch_mac(Bytes& frame, ByteView mac) {
    if (mac.size != kMacLength) {
        return Status::failure(Error::InvalidArgument, "MAC must be 16 bytes");
    }
    std::size_t offset = 0;
    if (!find_mac_location(ByteView{frame}, offset)) {
        return Status::failure(Error::MissingAttribute, "AT_MAC was not found");
    }
    std::memcpy(frame.data() + offset, mac.data, kMacLength);
    return Status::success();
}

Status zero_mac_value(Bytes& frame) {
    std::size_t offset = 0;
    if (!find_mac_location(ByteView{frame}, offset)) {
        return Status::failure(Error::MissingAttribute, "AT_MAC was not found");
    }
    std::fill(frame.begin() + static_cast<std::ptrdiff_t>(offset),
              frame.begin() + static_cast<std::ptrdiff_t>(offset + kMacLength), 0);
    return Status::success();
}

Status mac_value_span(ByteView frame, ByteView& mac_out) {
    std::size_t offset = 0;
    if (!find_mac_location(frame, offset)) {
        return Status::failure(Error::MissingAttribute, "AT_MAC was not found");
    }
    mac_out = ByteView{frame.data + offset, kMacLength};
    return Status::success();
}

}  // namespace eapaka
