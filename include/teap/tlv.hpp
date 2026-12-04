#pragma once

#include "teap/bytes.hpp"
#include "teap/protocol.hpp"
#include "teap/status.hpp"

#include <vector>

namespace teap {

struct TlvRecord {
    std::uint16_t type = 0;
    bool mandatory = false;
    bool reserved_bit = false;
    Bytes value;
    Bytes raw;
};

struct TlvMessage {
    Bytes raw;
    std::vector<TlvRecord> tlvs;

    const TlvRecord* find(std::uint16_t type) const;
    const TlvRecord* find(TlvType type) const { return find(static_cast<std::uint16_t>(type)); }

    std::vector<const TlvRecord*> find_all(std::uint16_t type) const;
    bool contains(std::uint16_t type) const { return find(type) != nullptr; }
};

struct TlvParseOptions {
    bool reject_unknown_mandatory = true;
    bool reject_reserved_bit = true;
    std::size_t max_stream_bytes = 64U * 1024U;
};

Status parse_tlv_stream(ByteView payload, TlvMessage& message,
                        const TlvParseOptions& options = {});

Bytes encode_tlv(std::uint16_t type, ByteView value, bool mandatory = true,
                 bool reserved_bit = false);

Bytes encode_result_status(ResultStatus status);
Status decode_result_status(const TlvRecord& tlv, ResultStatus& status);

Bytes encode_identity_type(IdentityTypeValue identity_type);
Status decode_identity_type(const TlvRecord& tlv, IdentityTypeValue& identity_type);

Bytes encode_error_code(std::uint16_t error_code);
Status decode_error_code(const TlvRecord& tlv, std::uint16_t& error_code);

Bytes encode_nak_tlv(ByteView nak_value, bool mandatory = true);

Bytes encode_eap_payload(ByteView eap_packet);

Bytes encode_basic_password_auth_response(ByteView username, ByteView password);
Status decode_basic_password_auth_response(const TlvRecord& tlv, bool& has_username,
                                           Bytes& username, Bytes& password);

bool is_known_tlv_type(std::uint16_t type) noexcept;

} // namespace teap
