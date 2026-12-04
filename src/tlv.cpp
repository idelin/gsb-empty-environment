#include "teap/tlv.hpp"

#include <stdexcept>

namespace teap {

const TlvRecord* TlvMessage::find(std::uint16_t type) const {
    for (const TlvRecord& tlv : tlvs) {
        if (tlv.type == type) {
            return &tlv;
        }
    }
    return nullptr;
}

std::vector<const TlvRecord*> TlvMessage::find_all(std::uint16_t type) const {
    std::vector<const TlvRecord*> result;
    for (const TlvRecord& tlv : tlvs) {
        if (tlv.type == type) {
            result.push_back(&tlv);
        }
    }
    return result;
}

bool is_known_tlv_type(std::uint16_t type) noexcept {
    switch (static_cast<TlvType>(type)) {
        case TlvType::AuthorityId:
        case TlvType::IdentityType:
        case TlvType::Result:
        case TlvType::Nak:
        case TlvType::Error:
        case TlvType::ChannelBinding:
        case TlvType::VendorSpecific:
        case TlvType::RequestAction:
        case TlvType::EapPayload:
        case TlvType::IntermediateResult:
        case TlvType::PacDeprecated:
        case TlvType::CryptoBinding:
        case TlvType::BasicPasswordAuthRequest:
        case TlvType::BasicPasswordAuthResponse:
        case TlvType::Pkcs7:
        case TlvType::Pkcs10:
        case TlvType::TrustedServerRoot:
        case TlvType::CsrAttributes:
        case TlvType::IdentityHint:
            return true;
        default:
            return false;
    }
}

Status parse_tlv_stream(ByteView payload, TlvMessage& message,
                        const TlvParseOptions& options) {
    message = TlvMessage{};
    message.raw.assign(payload.data(), payload.data() + payload.size());

    if (payload.size() > options.max_stream_bytes) {
        return Status::failure(ErrorCode::LengthOverflow,
                               "TLV stream exceeds configured maximum");
    }

    std::size_t offset = 0;
    while (offset < payload.size()) {
        if (payload.size() - offset < 4) {
            return Status::failure(ErrorCode::TlvTruncated,
                                   "TLV header is truncated at offset " +
                                       std::to_string(offset));
        }

        const Byte* header = payload.data() + offset;
        const std::uint16_t header_word = load_be16(header);
        const std::uint16_t value_length = load_be16(header + 2);
        const std::uint16_t type = static_cast<std::uint16_t>(
            header_word & TLV_TYPE_MASK);
        const bool mandatory = (header_word & TLV_MANDATORY_BIT) != 0;
        const bool reserved_bit = (header_word & TLV_RESERVED_BIT) != 0;

        const std::size_t total_length = static_cast<std::size_t>(4) + value_length;
        if (total_length > payload.size() - offset) {
            return Status::failure(ErrorCode::TlvTruncated,
                                   "TLV value exceeds enclosing stream at offset " +
                                       std::to_string(offset));
        }

        if (options.reject_reserved_bit && reserved_bit) {
            return Status::failure(ErrorCode::ReservedTlvBit,
                                   "TLV reserved bit is set for type " +
                                       std::to_string(type));
        }

        if (options.reject_unknown_mandatory && mandatory && !is_known_tlv_type(type)) {
            return Status::failure(ErrorCode::UnknownMandatoryTlv,
                                  "unknown mandatory TLV type " + std::to_string(type));
        }

        TlvRecord record;
        record.type = type;
        record.mandatory = mandatory;
        record.reserved_bit = reserved_bit;
        record.raw.assign(payload.data() + offset,
                          payload.data() + offset + total_length);
        record.value.assign(payload.data() + offset + 4,
                            payload.data() + offset + total_length);
        message.tlvs.push_back(std::move(record));
        offset += total_length;
    }

    return Status::success();
}

Bytes encode_tlv(std::uint16_t type, ByteView value, bool mandatory, bool reserved_bit) {
    if (type > TLV_TYPE_MASK) {
        throw std::invalid_argument("TLV type exceeds 14-bit field");
    }
    if (value.size() > 0xFFFFu) {
        throw std::invalid_argument("TLV value exceeds 16-bit length field");
    }

    Bytes result;
    result.reserve(4 + value.size());
    const std::uint16_t header = static_cast<std::uint16_t>(
        (mandatory ? TLV_MANDATORY_BIT : 0) |
        (reserved_bit ? TLV_RESERVED_BIT : 0) | (type & TLV_TYPE_MASK));
    const std::uint16_t length = static_cast<std::uint16_t>(value.size());
    result.push_back(static_cast<Byte>((header >> 8) & 0xFFu));
    result.push_back(static_cast<Byte>(header & 0xFFu));
    result.push_back(static_cast<Byte>((length >> 8) & 0xFFu));
    result.push_back(static_cast<Byte>(length & 0xFFu));
    result.insert(result.end(), value.data(), value.data() + value.size());
    return result;
}

Bytes encode_result_status(ResultStatus status) {
    Bytes value(2);
    store_be16(value.data(), static_cast<std::uint16_t>(status));
    return value;
}

Status decode_result_status(const TlvRecord& tlv, ResultStatus& status) {
    if (tlv.value.size() != 2) {
        return Status::failure(ErrorCode::InvalidResultValue,
                               "Result/Intermediate-Result TLV must contain two bytes");
    }
    const std::uint16_t value = load_be16(tlv.value.data());
    if (value == static_cast<std::uint16_t>(ResultStatus::Success)) {
        status = ResultStatus::Success;
    } else if (value == static_cast<std::uint16_t>(ResultStatus::Failure)) {
        status = ResultStatus::Failure;
    } else {
        return Status::failure(ErrorCode::InvalidResultValue,
                               "unsupported result status " + std::to_string(value));
    }
    return Status::success();
}

Bytes encode_identity_type(IdentityTypeValue identity_type) {
    return encode_result_status(static_cast<ResultStatus>(
        static_cast<std::uint16_t>(identity_type)));
}

Status decode_identity_type(const TlvRecord& tlv, IdentityTypeValue& identity_type) {
    if (tlv.value.size() != 2) {
        return Status::failure(ErrorCode::InvalidIdentityType,
                               "Identity-Type TLV must contain two bytes");
    }
    const std::uint16_t value = load_be16(tlv.value.data());
    if (value == static_cast<std::uint16_t>(IdentityTypeValue::User) ||
        value == static_cast<std::uint16_t>(IdentityTypeValue::Machine)) {
        identity_type = static_cast<IdentityTypeValue>(value);
        return Status::success();
    }
    return Status::failure(ErrorCode::InvalidIdentityType,
                           "unsupported identity type " + std::to_string(value));
}

Bytes encode_error_code(std::uint16_t error_code) {
    Bytes value(2);
    store_be16(value.data(), error_code);
    return encode_tlv(static_cast<std::uint16_t>(TlvType::Error), value, true);
}

Status decode_error_code(const TlvRecord& tlv, std::uint16_t& error_code) {
    if (tlv.value.size() != 2) {
        return Status::failure(ErrorCode::InvalidTlvLength,
                               "Error TLV must contain a two-byte error code");
    }
    error_code = load_be16(tlv.value.data());
    return Status::success();
}

Bytes encode_nak_tlv(ByteView nak_value, bool mandatory) {
    return encode_tlv(static_cast<std::uint16_t>(TlvType::Nak), nak_value, mandatory);
}

Bytes encode_eap_payload(ByteView eap_packet) {
    return encode_tlv(static_cast<std::uint16_t>(TlvType::EapPayload), eap_packet, true);
}

Bytes encode_basic_password_auth_response(ByteView username, ByteView password) {
    if (username.size() > 0xFFu || password.size() > 0xFFu) {
        throw std::invalid_argument("Basic password fields exceed one-octet length");
    }
    Bytes value;
    value.reserve(2 + username.size() + password.size());
    value.push_back(static_cast<Byte>(username.size()));
    value.insert(value.end(), username.data(), username.data() + username.size());
    value.push_back(static_cast<Byte>(password.size()));
    value.insert(value.end(), password.data(), password.data() + password.size());
    return encode_tlv(static_cast<std::uint16_t>(TlvType::BasicPasswordAuthResponse),
                      value, true);
}

Status decode_basic_password_auth_response(const TlvRecord& tlv, bool& has_username,
                                           Bytes& username, Bytes& password) {
    has_username = false;
    username.clear();
    password.clear();
    if (tlv.type != static_cast<std::uint16_t>(TlvType::BasicPasswordAuthResponse)) {
        return Status::failure(ErrorCode::InvalidPasswordTlv,
                               "TLV is not Basic-Password-Auth-Response");
    }
    if (tlv.value.size() < 2) {
        return Status::failure(ErrorCode::InvalidPasswordTlv,
                               "Basic-Password-Auth-Response is truncated");
    }

    const std::size_t username_length = tlv.value[0];
    const std::size_t username_start = 1;
    const std::size_t password_length_offset = username_start + username_length;
    if (password_length_offset >= tlv.value.size()) {
        return Status::failure(ErrorCode::InvalidPasswordTlv,
                               "username length overruns password length field");
    }
    const std::size_t password_length = tlv.value[password_length_offset];
    const std::size_t password_start = password_length_offset + 1;
    const std::size_t expected_size = password_start + password_length;
    if (expected_size != tlv.value.size()) {
        return Status::failure(ErrorCode::InvalidPasswordTlv,
                               "Basic-Password-Auth-Response has trailing or truncated data");
    }

    username.assign(tlv.value.begin() + username_start,
                    tlv.value.begin() + password_length_offset);
    password.assign(tlv.value.begin() + password_start, tlv.value.end());
    has_username = true;
    return Status::success();
}

} // namespace teap
