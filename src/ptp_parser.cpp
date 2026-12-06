#include "ptp_security/ptp_parser.hpp"

#include <algorithm>
#include <cstring>

namespace ptpsec {

namespace {

struct ChainWalk {
    bool ok = false;
    Status status = Status::TlvChainTruncated;
    std::string error;
    std::vector<Tlv> tlvs;
};

std::size_t fixedMessageBodySize(std::uint8_t message_type) {
    switch (static_cast<PtpMessageType>(message_type)) {
        case PtpMessageType::Sync:
        case PtpMessageType::DelayRequest:
        case PtpMessageType::PdelayRequest:
        case PtpMessageType::FollowUp:
        case PtpMessageType::Signaling:
            return 10; // Timestamp or targetPortIdentity.
        case PtpMessageType::PdelayResponse:
        case PtpMessageType::DelayResponse:
        case PtpMessageType::PdelayResponseFollowUp:
            return 20; // Timestamp plus requesting PortIdentity.
        case PtpMessageType::Announce:
            return 29;
        case PtpMessageType::Management:
            return 0; // Management payload is itself TLV-framed.
        default:
            return 0;
    }
}

ChainWalk walkTlvChain(const ByteVector& packet, std::size_t start) {
    ChainWalk result;
    std::size_t offset = start;

    while (offset < packet.size()) {
        if (packet.size() - offset < kPtpTlvHeaderSize) {
            result.error = "TLV header is truncated";
            return result;
        }

        const std::uint16_t type = readBe16(packet.data() + offset);
        const std::uint16_t length = readBe16(packet.data() + offset + 2);
        const std::size_t value_offset = offset + kPtpTlvHeaderSize;
        const std::size_t end_offset = value_offset + static_cast<std::size_t>(length);

        if (end_offset > packet.size()) {
            result.error = "TLV value extends beyond declared PTP message";
            return result;
        }

        Tlv tlv;
        tlv.type = type;
        tlv.length = length;
        tlv.offset = offset;
        tlv.value.assign(packet.begin() + static_cast<std::ptrdiff_t>(value_offset),
                         packet.begin() + static_cast<std::ptrdiff_t>(end_offset));
        result.tlvs.push_back(std::move(tlv));
        offset = end_offset;
    }

    result.ok = true;
    return result;
}

AuthenticationTlv parseAuthBaseImpl(const Tlv& tlv) {
    AuthenticationTlv auth;
    auth.tlv_offset = tlv.offset;
    auth.tlv_length_field = tlv.length;
    if (tlv.value.size() >= 6) {
        auth.spp = tlv.value[0];
        auth.sec_param_indicator = tlv.value[1];
        auth.key_id = readBe32(tlv.value.data() + 2);
    }
    return auth;
}

} // namespace

AuthenticationTlv parseAuthenticationBase(const Tlv& tlv) {
    return parseAuthBaseImpl(tlv);
}

ParseResult parsePtpMessage(const ByteVector& packet) {
    ParseResult result;

    if (packet.size() < kPtpCommonHeaderSize) {
        result.status = Status::MalformedPacket;
        result.error = "PTP common header requires 34 bytes";
        return result;
    }

    const std::uint8_t version = static_cast<std::uint8_t>(packet[1] & 0x0F);
    if (version != kPtpVersionPtp2) {
        result.status = Status::UnsupportedVersion;
        result.error = "only PTPv2 (versionPTP=2) is supported";
        return result;
    }

    const std::uint16_t declared_length = readBe16(packet.data() + 2);
    if (declared_length < kPtpCommonHeaderSize ||
        static_cast<std::size_t>(declared_length) > packet.size()) {
        result.status = Status::BadMessageLength;
        result.error = "messageLength is outside the supplied packet";
        return result;
    }

    PtpMessage message;
    message.raw.assign(packet.begin(),
                       packet.begin() + static_cast<std::ptrdiff_t>(declared_length));

    PtpHeader& header = message.header;
    header.message_type = static_cast<std::uint8_t>(message.raw[0] & 0x0F);
    header.transport_specific = static_cast<std::uint8_t>(message.raw[0] >> 4);
    header.version_ptp = version;
    header.message_length = declared_length;
    header.domain_number = message.raw[4];
    header.reserved_byte = message.raw[5];
    header.flag_field = readBe16(message.raw.data() + 6);
    header.correction_field_raw = readBe64(message.raw.data() + 8);
    std::memcpy(header.reserved_after_correction.data(), message.raw.data() + 16, 4);
    header.source_port_identity = PortIdentity::decode(message.raw.data() + 20);
    header.sequence_id = readBe16(message.raw.data() + 30);
    header.control_field = message.raw[32];
    header.log_message_interval = message.raw[33];

    const std::size_t body_size = fixedMessageBodySize(header.message_type);
    std::vector<std::size_t> candidate_starts;
    if (kPtpCommonHeaderSize + body_size <= message.raw.size()) {
        candidate_starts.push_back(kPtpCommonHeaderSize + body_size);
    }
    candidate_starts.push_back(kPtpCommonHeaderSize);

    ChainWalk selected;
    bool have_selected = false;
    for (std::size_t start : candidate_starts) {
        ChainWalk walk = walkTlvChain(message.raw, start);
        if (!walk.ok) {
            continue;
        }

        const bool has_auth = std::any_of(walk.tlvs.begin(), walk.tlvs.end(),
                                          [](const Tlv& tlv) {
                                              return tlv.type == kAuthenticationTlvType;
                                          });
        if (!have_selected || has_auth) {
            selected = std::move(walk);
            message.tlv_start = start;
            have_selected = true;
            if (has_auth) {
                break;
            }
        }
    }

    if (!have_selected) {
        result.status = Status::TlvChainTruncated;
        result.error = "could not walk a complete PTP TLV chain";
        result.message = std::move(message);
        return result;
    }

    message.tlvs = std::move(selected.tlvs);
    for (const Tlv& tlv : message.tlvs) {
        if (tlv.type == kAuthenticationTlvType) {
            message.authentication_tlvs.push_back(parseAuthenticationBase(tlv));
        }
    }

    result.ok = true;
    result.status = Status::Ok;
    result.message = std::move(message);
    return result;
}

AuthDecodeResult decodeAuthenticationTlv(const Tlv& tlv, const AuthLayout& layout) {
    AuthDecodeResult result;
    result.auth.tlv_offset = tlv.offset;
    result.auth.tlv_length_field = tlv.length;

    const ByteVector& value = tlv.value;
    if (value.size() < 6) {
        result.status = Status::InvalidIcvLength;
        result.error = "Authentication TLV value is shorter than SPP/indicator/KeyID";
        return result;
    }

    AuthenticationTlv& auth = result.auth;
    auth.spp = value[0];
    auth.sec_param_indicator = value[1];
    auth.key_id = readBe32(value.data() + 2);

    if ((auth.sec_param_indicator & ~kAuthKnownFlagMask) != 0) {
        result.status = Status::UnsupportedAuthIndicator;
        result.error = "Authentication TLV contains unknown SecParamIndicator bits";
        return result;
    }

    std::size_t position = 6;

    if ((auth.sec_param_indicator & kAuthFlagDisclosedKeyPresent) != 0) {
        std::size_t disclosed_length = layout.disclosed_key_length;
        if (disclosed_length == 0) {
            const std::size_t fixed_tail = layout.sequence_no_length +
                                           layout.reserved_length +
                                           layout.expected_icv_length;
            if (value.size() < position + fixed_tail) {
                result.status = Status::InvalidIcvLength;
                result.error = "Authentication TLV is too short for disclosedKey and ICV";
                return result;
            }
            disclosed_length = value.size() - position - fixed_tail;
        }

        if (disclosed_length == 0 || position + disclosed_length > value.size()) {
            result.status = Status::InvalidIcvLength;
            result.error = "invalid disclosedKey length";
            return result;
        }
        auth.disclosed_key.assign(value.begin() + static_cast<std::ptrdiff_t>(position),
                                  value.begin() + static_cast<std::ptrdiff_t>(position + disclosed_length));
        position += disclosed_length;
    }

    if ((auth.sec_param_indicator & kAuthFlagSequenceNoPresent) != 0) {
        std::size_t sequence_length = layout.sequence_no_length;
        if (sequence_length == 0) {
            sequence_length = 2;
        }
        if (position + sequence_length > value.size()) {
            result.status = Status::TlvChainTruncated;
            result.error = "sequenceNo field is truncated";
            return result;
        }
        auth.sequence_no.assign(value.begin() + static_cast<std::ptrdiff_t>(position),
                                value.begin() + static_cast<std::ptrdiff_t>(position + sequence_length));
        position += sequence_length;
    }

    if ((auth.sec_param_indicator & kAuthFlagReservedPresent) != 0) {
        std::size_t reserved_length = layout.reserved_length;
        if (position + reserved_length > value.size()) {
            result.status = Status::TlvChainTruncated;
            result.error = "RES field is truncated";
            return result;
        }
        auth.reserved_field.assign(value.begin() + static_cast<std::ptrdiff_t>(position),
                                   value.begin() + static_cast<std::ptrdiff_t>(position + reserved_length));
        position += reserved_length;
    }

    auth.actual_icv_length = value.size() - position;
    if (auth.actual_icv_length != layout.expected_icv_length) {
        result.status = auth.actual_icv_length < layout.expected_icv_length
                            ? Status::IcvTruncated
                            : Status::InvalidIcvLength;
        result.error = "ICV length does not match the security association profile";
        return result;
    }

    auth.icv.assign(value.begin() + static_cast<std::ptrdiff_t>(position), value.end());
    auth.icv_offset = tlv.offset + kPtpTlvHeaderSize + position;
    auth.covered_length = auth.icv_offset;
    auth.decoded = true;

    result.ok = true;
    result.status = Status::Ok;
    return result;
}

AuthDecodeResult decodeAuthenticationTlv(const Tlv& tlv) {
    return decodeAuthenticationTlv(tlv, AuthLayout{});
}

std::string replayKeyString(std::uint8_t domain, const PortIdentity& source,
                           std::uint8_t message_type, std::uint8_t spp) {
    return "domain=" + std::to_string(domain) +
           " source=" + source.toString() +
           " type=" + std::to_string(message_type) +
           " spp=" + std::to_string(spp);
}

} // namespace ptpsec
