#include "rpki_rtr/rtr.hpp"

#include <cstring>
#include <limits>

namespace rpki_rtr {

namespace {

ProtocolError make_error(DiagnosticCode code, WireErrorCode wire_code, std::string message,
                        size_t offset = 0, std::optional<PduType> pdu_type = std::nullopt) {
    return ProtocolError{code, wire_code, std::move(message), offset, pdu_type};
}

ParseResult parse_failure(ProtocolError error) {
    return ParseResult{false, Pdu{}, std::move(error)};
}

class Reader {
public:
    Reader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    size_t position() const noexcept { return position_; }

    void require(size_t count) const {
        if (position_ + count > size_) {
            throw make_error(DiagnosticCode::CorruptData, WireErrorCode::CorruptData,
                             "PDU extends beyond declared length", position_);
        }
    }

    uint8_t read_u8() {
        require(1);
        return data_[position_++];
    }

    uint16_t read_u16() {
        require(2);
        uint16_t value = static_cast<uint16_t>(data_[position_]) << 8;
        value |= data_[position_ + 1];
        position_ += 2;
        return value;
    }

    uint32_t read_u32() {
        require(4);
        uint32_t value = static_cast<uint32_t>(data_[position_]) << 24;
        value |= static_cast<uint32_t>(data_[position_ + 1]) << 16;
        value |= static_cast<uint32_t>(data_[position_ + 2]) << 8;
        value |= data_[position_ + 3];
        position_ += 4;
        return value;
    }

    const uint8_t* read_bytes(size_t count) {
        require(count);
        const uint8_t* result = data_ + position_;
        position_ += count;
        return result;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t position_ = 0;
};

void write_u16(std::vector<uint8_t>& out, size_t offset, uint16_t value) {
    out[offset] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    out[offset + 1] = static_cast<uint8_t>(value & 0xFFU);
}

void write_u32(std::vector<uint8_t>& out, size_t offset, uint32_t value) {
    out[offset] = static_cast<uint8_t>((value >> 24) & 0xFFU);
    out[offset + 1] = static_cast<uint8_t>((value >> 16) & 0xFFU);
    out[offset + 2] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    out[offset + 3] = static_cast<uint8_t>(value & 0xFFU);
}

template <size_t ArraySize>
void copy_bytes(std::array<uint8_t, ArraySize>& destination, const uint8_t* source, size_t count) {
    for (size_t i = 0; i < count; ++i) destination[i] = source[i];
}

bool host_bits_are_zero(uint8_t prefix_length, uint8_t address_bits,
                        const std::array<uint8_t, 16>& address) {
    for (uint8_t byte_index = 0; byte_index < address_bits / 8; ++byte_index) {
        uint8_t host_mask = 0;
        for (uint8_t bit_in_byte = 0; bit_in_byte < 8; ++bit_in_byte) {
            const uint8_t bit_index = static_cast<uint8_t>(byte_index * 8 + bit_in_byte);
            if (bit_index >= prefix_length) {
                host_mask |= static_cast<uint8_t>(1U << (7 - bit_in_byte));
            }
        }
        if ((address[byte_index] & host_mask) != 0) return false;
    }
    return true;
}

ProtocolError prefix_error(const Pdu& pdu, const std::string& message, size_t offset = 8) {
    return make_error(DiagnosticCode::CorruptData, WireErrorCode::CorruptData, message, offset,
                      pdu.type);
}

} // namespace

WireErrorCode wire_code_for(DiagnosticCode code) {
    switch (code) {
    case DiagnosticCode::CorruptData:
    case DiagnosticCode::SerialRollback:
        return WireErrorCode::CorruptData;
    case DiagnosticCode::InvalidRequest:
        return WireErrorCode::InvalidRequest;
    case DiagnosticCode::UnsupportedProtocolVersion:
        return WireErrorCode::UnsupportedProtocolVersion;
    case DiagnosticCode::UnsupportedPduType:
        return WireErrorCode::UnsupportedPduType;
    case DiagnosticCode::DuplicateAnnouncement:
        return WireErrorCode::DuplicateAnnouncement;
    case DiagnosticCode::WithdrawalUnknownRecord:
        return WireErrorCode::WithdrawalOfUnknownRecord;
    case DiagnosticCode::UnexpectedProtocolVersion:
        return WireErrorCode::UnexpectedProtocolVersion;
    case DiagnosticCode::RemoteProtocolError:
    case DiagnosticCode::SessionStateError:
        return WireErrorCode::InternalError;
    }
    return WireErrorCode::CorruptData;
}

DiagnosticCode diagnostic_code_for_wire(WireErrorCode code) {
    switch (code) {
    case WireErrorCode::CorruptData:
        return DiagnosticCode::CorruptData;
    case WireErrorCode::InvalidRequest:
        return DiagnosticCode::InvalidRequest;
    case WireErrorCode::UnsupportedProtocolVersion:
        return DiagnosticCode::UnsupportedProtocolVersion;
    case WireErrorCode::UnsupportedPduType:
        return DiagnosticCode::UnsupportedPduType;
    case WireErrorCode::WithdrawalOfUnknownRecord:
        return DiagnosticCode::WithdrawalUnknownRecord;
    case WireErrorCode::DuplicateAnnouncement:
        return DiagnosticCode::DuplicateAnnouncement;
    case WireErrorCode::UnexpectedProtocolVersion:
        return DiagnosticCode::UnexpectedProtocolVersion;
    case WireErrorCode::InternalError:
    case WireErrorCode::NoDataAvailable:
        return DiagnosticCode::RemoteProtocolError;
    }
    return DiagnosticCode::RemoteProtocolError;
}

const char* diagnostic_name(DiagnosticCode code) {
    switch (code) {
    case DiagnosticCode::CorruptData: return "Corrupt Data";
    case DiagnosticCode::InvalidRequest: return "Invalid Request";
    case DiagnosticCode::UnsupportedProtocolVersion: return "Unsupported Protocol Version";
    case DiagnosticCode::DuplicateAnnouncement: return "Duplicate Announcement";
    case DiagnosticCode::WithdrawalUnknownRecord: return "Withdrawal of Unknown Record";
    case DiagnosticCode::UnexpectedProtocolVersion: return "Unexpected Protocol Version";
    case DiagnosticCode::UnsupportedPduType: return "Unsupported PDU Type";
    case DiagnosticCode::SerialRollback: return "Serial rollback rejected by RFC 1982 arithmetic";
    case DiagnosticCode::RemoteProtocolError: return "Remote protocol error";
    case DiagnosticCode::SessionStateError: return "Session state error";
    }
    return "Unknown diagnostic";
}

bool is_valid_utf8(const std::string& text) {
    size_t index = 0;
    while (index < text.size()) {
        const unsigned char lead = static_cast<unsigned char>(text[index]);
        if (lead <= 0x7F) {
            ++index;
            continue;
        }

        size_t continuation_count = 0;
        uint32_t codepoint = 0;
        uint32_t minimum_codepoint = 0;
        if ((lead & 0xE0U) == 0xC0U) {
            continuation_count = 1;
            codepoint = lead & 0x1FU;
            minimum_codepoint = 0x80;
            if (lead < 0xC2U) return false;
        } else if ((lead & 0xF0U) == 0xE0U) {
            continuation_count = 2;
            codepoint = lead & 0x0FU;
            minimum_codepoint = 0x800;
        } else if ((lead & 0xF8U) == 0xF0U) {
            continuation_count = 3;
            codepoint = lead & 0x07U;
            minimum_codepoint = 0x10000;
            if (lead > 0xF4U) return false;
        } else {
            return false;
        }

        if (index + continuation_count >= text.size()) return false;
        for (size_t step = 1; step <= continuation_count; ++step) {
            const unsigned char continuation = static_cast<unsigned char>(text[index + step]);
            if ((continuation & 0xC0U) != 0x80U) return false;
            codepoint = (codepoint << 6) | (continuation & 0x3FU);
        }
        if (codepoint < minimum_codepoint || codepoint > 0x10FFFFU ||
            (codepoint >= 0xD800U && codepoint <= 0xDFFFU)) {
            return false;
        }
        index += continuation_count + 1;
    }
    return true;
}

std::optional<ProtocolError> validate_pdu(const Pdu& pdu) {
    if (pdu.protocol_version > kProtocolVersion2) {
        return make_error(DiagnosticCode::UnsupportedProtocolVersion,
                          WireErrorCode::UnsupportedProtocolVersion,
                          "protocol version is not supported", 0, pdu.type);
    }

    const bool has_flags = pdu.type == PduType::Ipv4Prefix || pdu.type == PduType::Ipv6Prefix ||
                           pdu.type == PduType::RouterKey || pdu.type == PduType::Aspa;
    if (has_flags && pdu.flags > 1) {
        return make_error(DiagnosticCode::CorruptData, WireErrorCode::CorruptData,
                          "Flags must be 0 (withdraw) or 1 (announce)", 8, pdu.type);
    }

    switch (pdu.type) {
    case PduType::SerialNotify:
    case PduType::SerialQuery:
    case PduType::ResetQuery:
    case PduType::CacheResponse:
    case PduType::CacheReset:
        return std::nullopt;

    case PduType::EndOfData:
        if (pdu.protocol_version == kProtocolVersion0) return std::nullopt;
        if (!valid_timers(Timers{pdu.refresh_interval, pdu.retry_interval, pdu.expire_interval})) {
            return make_error(DiagnosticCode::CorruptData, WireErrorCode::CorruptData,
                              "End of Data timer is outside RFC 8210 allowed range", 12, pdu.type);
        }
        return std::nullopt;

    case PduType::Ipv4Prefix:
        if (pdu.prefix_length > pdu.max_length || pdu.max_length > 32) {
            return prefix_error(pdu, "IPv4 prefix lengths violate PrefixLen <= MaxLen <= 32", 10);
        }
        if (!host_bits_are_zero(pdu.prefix_length, 32, pdu.address)) {
            return prefix_error(pdu, "IPv4 prefix host bits must be zero", 12);
        }
        return std::nullopt;

    case PduType::Ipv6Prefix:
        if (pdu.prefix_length > pdu.max_length || pdu.max_length > 128) {
            return prefix_error(pdu, "IPv6 prefix lengths violate PrefixLen <= MaxLen <= 128", 10);
        }
        if (!host_bits_are_zero(pdu.prefix_length, 128, pdu.address)) {
            return prefix_error(pdu, "IPv6 prefix host bits must be zero", 12);
        }
        return std::nullopt;

    case PduType::RouterKey:
        if (pdu.protocol_version == kProtocolVersion0) {
            return make_error(DiagnosticCode::UnexpectedProtocolVersion,
                              WireErrorCode::UnexpectedProtocolVersion,
                              "Router Key PDU requires protocol version 1 or 2", 0, pdu.type);
        }
        return std::nullopt;

    case PduType::Aspa: {
        if (pdu.protocol_version != kProtocolVersion2) {
            return make_error(DiagnosticCode::UnsupportedPduType,
                              WireErrorCode::UnsupportedPduType,
                              "ASPA PDU requires RPKI-RTR protocol version 2", 0, pdu.type);
        }
        for (size_t i = 1; i < pdu.provider_asns.size(); ++i) {
            if (pdu.provider_asns[i - 1] >= pdu.provider_asns[i]) {
                return make_error(DiagnosticCode::CorruptData, WireErrorCode::CorruptData,
                                  "ASPA Provider AS list must be strictly ascending and unique",
                                  16 + i * 4, pdu.type);
            }
        }
        if (pdu.flags == 0 && !pdu.provider_asns.empty()) {
            return make_error(DiagnosticCode::CorruptData, WireErrorCode::CorruptData,
                              "ASPA withdrawal must contain an empty Provider AS list", 12,
                              pdu.type);
        }
        return std::nullopt;
    }

    case PduType::ErrorReport:
        if (!is_valid_utf8(pdu.error_text)) {
            return make_error(DiagnosticCode::CorruptData, WireErrorCode::CorruptData,
                              "Error text is not valid UTF-8", 0, pdu.type);
        }
        return std::nullopt;
    }

    return make_error(DiagnosticCode::UnsupportedPduType, WireErrorCode::UnsupportedPduType,
                      "unknown RPKI-RTR PDU type", 1, pdu.type);
}

ParseResult parse_pdu(const uint8_t* data, size_t size, const CodecOptions& options) {
    if (data == nullptr || size < 8) {
        return parse_failure(make_error(DiagnosticCode::CorruptData, WireErrorCode::CorruptData,
                                        "common PDU header is truncated", 0));
    }

    try {
        Reader reader(data, size);
        const uint8_t version = reader.read_u8();
        const uint8_t type_raw = reader.read_u8();
        const uint16_t session_id = reader.read_u16();
        const uint32_t length = reader.read_u32();
        const PduType type = static_cast<PduType>(type_raw);

        Pdu pdu;
        pdu.protocol_version = version;
        pdu.type = type;
        pdu.session_id = session_id;
        pdu.length = length;

        if (length < 8) {
            return parse_failure(make_error(DiagnosticCode::CorruptData,
                                            WireErrorCode::CorruptData,
                                            "PDU Length must include the 8-octet header", 4, type));
        }
        if (length > options.max_frame_bytes) {
            return parse_failure(make_error(DiagnosticCode::CorruptData,
                                            WireErrorCode::CorruptData,
                                            "PDU Length exceeds configured maximum", 4, type));
        }
        if (static_cast<size_t>(length) != size) {
            return parse_failure(make_error(DiagnosticCode::CorruptData,
                                            WireErrorCode::CorruptData,
                                            "PDU buffer size does not equal declared Length", 4,
                                            type));
        }
        if (version > kProtocolVersion2) {
            return parse_failure(make_error(DiagnosticCode::UnsupportedProtocolVersion,
                                            WireErrorCode::UnsupportedProtocolVersion,
                                            "unsupported protocol version", 0, type));
        }

        switch (type) {
        case PduType::SerialNotify:
        case PduType::SerialQuery:
            if (length != 12) {
                return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                WireErrorCode::CorruptData,
                                                "Serial PDU must have fixed length 12", 4, type));
            }
            pdu.serial = reader.read_u32();
            break;

        case PduType::ResetQuery:
        case PduType::CacheResponse:
        case PduType::CacheReset:
            if (length != 8) {
                return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                WireErrorCode::CorruptData,
                                                "control PDU must have fixed length 8", 4, type));
            }
            break;

        case PduType::EndOfData:
            if (version == kProtocolVersion0) {
                if (length != 12) {
                    return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                    WireErrorCode::CorruptData,
                                                    "version 0 End of Data must have length 12", 4,
                                                    type));
                }
                pdu.serial = reader.read_u32();
            } else {
                if (length != 24) {
                    return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                    WireErrorCode::CorruptData,
                                                    "version 1/2 End of Data must have length 24",
                                                    4, type));
                }
                pdu.serial = reader.read_u32();
                pdu.refresh_interval = reader.read_u32();
                pdu.retry_interval = reader.read_u32();
                pdu.expire_interval = reader.read_u32();
            }
            break;

        case PduType::Ipv4Prefix:
            if (length != 20) {
                return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                WireErrorCode::CorruptData,
                                                "IPv4 Prefix PDU must have fixed length 20", 4,
                                                type));
            }
            pdu.flags = reader.read_u8();
            pdu.prefix_length = reader.read_u8();
            pdu.max_length = reader.read_u8();
            if (reader.read_u8() != 0) {
                return parse_failure(prefix_error(pdu, "IPv4 Prefix reserved byte must be zero", 11));
            }
            copy_bytes(pdu.address, reader.read_bytes(4), 4);
            pdu.asn = reader.read_u32();
            break;

        case PduType::Ipv6Prefix:
            if (length != 32) {
                return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                WireErrorCode::CorruptData,
                                                "IPv6 Prefix PDU must have fixed length 32", 4,
                                                type));
            }
            pdu.flags = reader.read_u8();
            pdu.prefix_length = reader.read_u8();
            pdu.max_length = reader.read_u8();
            if (reader.read_u8() != 0) {
                return parse_failure(prefix_error(pdu, "IPv6 Prefix reserved byte must be zero", 11));
            }
            copy_bytes(pdu.address, reader.read_bytes(16), 16);
            pdu.asn = reader.read_u32();
            break;

        case PduType::RouterKey: {
            if (length < 34) {
                return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                WireErrorCode::CorruptData,
                                                "Router Key PDU is shorter than SKI and ASN fields",
                                                4, type));
            }
            pdu.flags = reader.read_u8();
            if (reader.read_u8() != 0) {
                return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                WireErrorCode::CorruptData,
                                                "Router Key reserved byte must be zero", 9, type));
            }
            copy_bytes(pdu.ski, reader.read_bytes(kSkiLength), kSkiLength);
            pdu.asn = reader.read_u32();
            const size_t spki_length = static_cast<size_t>(length) - reader.position();
            const uint8_t* spki = reader.read_bytes(spki_length);
            pdu.subject_public_key_info.assign(spki, spki + spki_length);
            break;
        }

        case PduType::Aspa: {
            if (length < 16) {
                return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                WireErrorCode::CorruptData,
                                                "ASPA PDU is shorter than fixed fields", 4, type));
            }
            pdu.flags = reader.read_u8();
            if (reader.read_u8() != 0) {
                return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                WireErrorCode::CorruptData,
                                                "ASPA reserved byte must be zero", 9, type));
            }
            const uint16_t provider_count = reader.read_u16();
            pdu.customer_asn = reader.read_u32();
            const size_t expected_length = 16U + static_cast<size_t>(provider_count) * 4U;
            if (static_cast<size_t>(length) != expected_length) {
                return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                WireErrorCode::CorruptData,
                                                "ASPA Length does not match Provider AS Count",
                                                10, type));
            }
            pdu.provider_asns.reserve(provider_count);
            for (uint16_t i = 0; i < provider_count; ++i) {
                pdu.provider_asns.push_back(reader.read_u32());
            }
            break;
        }

        case PduType::ErrorReport: {
            if (length < 16) {
                return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                WireErrorCode::CorruptData,
                                                "Error Report PDU is shorter than fixed fields", 4,
                                                type));
            }
            pdu.error_code = reader.read_u16();
            const uint32_t encapsulated_length = reader.read_u32();
            const uint8_t* encapsulated = reader.read_bytes(encapsulated_length);
            pdu.encapsulated_pdu.assign(encapsulated, encapsulated + encapsulated_length);
            const uint16_t text_length = reader.read_u16();
            if (reader.position() + text_length != static_cast<size_t>(length)) {
                return parse_failure(make_error(DiagnosticCode::CorruptData,
                                                WireErrorCode::CorruptData,
                                                "Error Report text length does not match PDU Length",
                                                14 + encapsulated_length, type));
            }
            const uint8_t* text = reader.read_bytes(text_length);
            pdu.error_text.assign(reinterpret_cast<const char*>(text), text_length);
            break;
        }

        default:
            return parse_failure(make_error(DiagnosticCode::UnsupportedPduType,
                                            WireErrorCode::UnsupportedPduType,
                                            "unsupported PDU type", 1, type));
        }

        if (reader.position() != static_cast<size_t>(length)) {
            return parse_failure(make_error(DiagnosticCode::CorruptData,
                                            WireErrorCode::CorruptData,
                                            "PDU has trailing bytes after declared fields",
                                            reader.position(), type));
        }

        if (auto validation = validate_pdu(pdu); validation.has_value()) {
            return ParseResult{false, Pdu{}, *validation};
        }
        return ParseResult{true, std::move(pdu), ProtocolError{}};
    } catch (const ProtocolError& error) {
        return parse_failure(error);
    }
}

ParseResult parse_pdu(const std::vector<uint8_t>& data, const CodecOptions& options) {
    return parse_pdu(data.empty() ? nullptr : data.data(), data.size(), options);
}

EncodeResult encode_pdu_result(const Pdu& pdu) {
    if (auto validation = validate_pdu(pdu); validation.has_value()) {
        return EncodeResult{false, {}, *validation};
    }

    uint64_t length = 8;
    switch (pdu.type) {
    case PduType::SerialNotify:
    case PduType::SerialQuery:
    case PduType::EndOfData:
        length += 4;
        if (pdu.type == PduType::EndOfData && pdu.protocol_version != kProtocolVersion0) {
            length += 12;
        }
        break;
    case PduType::ResetQuery:
    case PduType::CacheResponse:
    case PduType::CacheReset:
        break;
    case PduType::Ipv4Prefix:
        length = 20;
        break;
    case PduType::Ipv6Prefix:
        length = 32;
        break;
    case PduType::RouterKey:
        length += 2 + kSkiLength + 4 + pdu.subject_public_key_info.size();
        break;
    case PduType::Aspa:
        if (pdu.provider_asns.size() > std::numeric_limits<uint16_t>::max()) {
            return EncodeResult{false, {}, make_error(DiagnosticCode::CorruptData,
                                                       WireErrorCode::CorruptData,
                                                       "ASPA Provider AS Count exceeds uint16 range",
                                                       10, pdu.type)};
        }
        length += 8 + static_cast<uint64_t>(pdu.provider_asns.size()) * 4;
        break;
    case PduType::ErrorReport:
        if (pdu.error_text.size() > std::numeric_limits<uint16_t>::max()) {
            return EncodeResult{false, {}, make_error(DiagnosticCode::CorruptData,
                                                       WireErrorCode::CorruptData,
                                                       "Error text exceeds uint16 length", 0,
                                                       pdu.type)};
        }
        if (pdu.encapsulated_pdu.size() > std::numeric_limits<uint32_t>::max()) {
            return EncodeResult{false, {}, make_error(DiagnosticCode::CorruptData,
                                                       WireErrorCode::CorruptData,
                                                       "Encapsulated PDU exceeds uint32 length", 0,
                                                       pdu.type)};
        }
        length += 2 + 4 + pdu.encapsulated_pdu.size() + 2 + pdu.error_text.size();
        break;
    default:
        return EncodeResult{false, {}, make_error(DiagnosticCode::UnsupportedPduType,
                                                   WireErrorCode::UnsupportedPduType,
                                                   "cannot encode unknown PDU type", 1, pdu.type)};
    }

    if (length > std::numeric_limits<uint32_t>::max()) {
        return EncodeResult{false, {}, make_error(DiagnosticCode::CorruptData,
                                                   WireErrorCode::CorruptData,
                                                   "encoded PDU exceeds uint32 Length", 4,
                                                   pdu.type)};
    }

    std::vector<uint8_t> out(static_cast<size_t>(length), 0);
    out[0] = pdu.protocol_version;
    out[1] = static_cast<uint8_t>(pdu.type);
    write_u16(out, 2, pdu.session_id);
    write_u32(out, 4, static_cast<uint32_t>(length));

    size_t offset = 8;
    switch (pdu.type) {
    case PduType::SerialNotify:
    case PduType::SerialQuery:
    case PduType::EndOfData:
        write_u32(out, offset, pdu.serial);
        offset += 4;
        if (pdu.type == PduType::EndOfData && pdu.protocol_version != kProtocolVersion0) {
            write_u32(out, offset, pdu.refresh_interval);
            write_u32(out, offset + 4, pdu.retry_interval);
            write_u32(out, offset + 8, pdu.expire_interval);
        }
        break;

    case PduType::ResetQuery:
    case PduType::CacheResponse:
    case PduType::CacheReset:
        break;

    case PduType::Ipv4Prefix:
    case PduType::Ipv6Prefix:
        out[offset++] = pdu.flags;
        out[offset++] = pdu.prefix_length;
        out[offset++] = pdu.max_length;
        out[offset++] = 0;
        if (pdu.type == PduType::Ipv4Prefix) {
            for (size_t i = 0; i < 4; ++i) out[offset++] = pdu.address[i];
        } else {
            for (uint8_t byte : pdu.address) out[offset++] = byte;
        }
        write_u32(out, offset, pdu.asn);
        break;

    case PduType::RouterKey:
        out[offset++] = pdu.flags;
        out[offset++] = 0;
        std::memcpy(out.data() + offset, pdu.ski.data(), kSkiLength);
        offset += kSkiLength;
        write_u32(out, offset, pdu.asn);
        offset += 4;
        if (!pdu.subject_public_key_info.empty()) {
            std::memcpy(out.data() + offset, pdu.subject_public_key_info.data(),
                        pdu.subject_public_key_info.size());
        }
        break;

    case PduType::Aspa:
        out[offset++] = pdu.flags;
        out[offset++] = 0;
        write_u16(out, offset, static_cast<uint16_t>(pdu.provider_asns.size()));
        offset += 2;
        write_u32(out, offset, pdu.customer_asn);
        offset += 4;
        for (uint32_t provider : pdu.provider_asns) {
            write_u32(out, offset, provider);
            offset += 4;
        }
        break;

    case PduType::ErrorReport:
        write_u16(out, offset, pdu.error_code);
        offset += 2;
        write_u32(out, offset, static_cast<uint32_t>(pdu.encapsulated_pdu.size()));
        offset += 4;
        if (!pdu.encapsulated_pdu.empty()) {
            std::memcpy(out.data() + offset, pdu.encapsulated_pdu.data(),
                        pdu.encapsulated_pdu.size());
        }
        offset += pdu.encapsulated_pdu.size();
        write_u16(out, offset, static_cast<uint16_t>(pdu.error_text.size()));
        offset += 2;
        if (!pdu.error_text.empty()) {
            std::memcpy(out.data() + offset, pdu.error_text.data(), pdu.error_text.size());
        }
        break;

    default:
        break;
    }

    return EncodeResult{true, std::move(out), ProtocolError{}};
}

std::vector<uint8_t> encode_pdu(const Pdu& pdu) {
    EncodeResult result = encode_pdu_result(pdu);
    if (!result.ok) throw RtrProtocolException(result.error);
    return std::move(result.bytes);
}

StreamDecoder::StreamDecoder(uint32_t max_frame_bytes) : max_frame_bytes_(max_frame_bytes) {}

void StreamDecoder::push(const uint8_t* data, size_t size) {
    if (data == nullptr || size == 0) return;
    buffer_.insert(buffer_.end(), data, data + size);
}

void StreamDecoder::push(const std::vector<uint8_t>& data) {
    push(data.data(), data.size());
}

DecodeOutcome StreamDecoder::poll() {
    if (failed_) {
        return DecodeOutcome{DecodeOutcome::Status::Error, Pdu{},
                             make_error(DiagnosticCode::SessionStateError,
                                        WireErrorCode::InternalError,
                                        "stream decoder is in failed state; call reset")};
    }
    if (buffer_.size() < 8) {
        return DecodeOutcome{DecodeOutcome::Status::NeedMore, Pdu{}, ProtocolError{}};
    }

    const uint32_t declared_length =
        (static_cast<uint32_t>(buffer_[4]) << 24) |
        (static_cast<uint32_t>(buffer_[5]) << 16) |
        (static_cast<uint32_t>(buffer_[6]) << 8) |
        static_cast<uint32_t>(buffer_[7]);

    if (declared_length < 8 || declared_length > max_frame_bytes_) {
        failed_ = true;
        return DecodeOutcome{DecodeOutcome::Status::Error, Pdu{},
                             make_error(DiagnosticCode::CorruptData,
                                        WireErrorCode::CorruptData,
                                        "invalid or oversized PDU Length in stream", 4)};
    }
    if (buffer_.size() < declared_length) {
        return DecodeOutcome{DecodeOutcome::Status::NeedMore, Pdu{}, ProtocolError{}};
    }

    ParseResult parsed = parse_pdu(buffer_.data(), declared_length, CodecOptions{max_frame_bytes_});
    buffer_.erase(buffer_.begin(), buffer_.begin() + declared_length);

    if (!parsed.ok) {
        return DecodeOutcome{DecodeOutcome::Status::Error, Pdu{}, std::move(parsed.error)};
    }
    return DecodeOutcome{DecodeOutcome::Status::Frame, std::move(parsed.pdu), ProtocolError{}};
}

void StreamDecoder::reset() {
    buffer_.clear();
    failed_ = false;
}

size_t StreamDecoder::buffered_bytes() const noexcept { return buffer_.size(); }

bool StreamDecoder::failed() const noexcept { return failed_; }

} // namespace rpki_rtr
