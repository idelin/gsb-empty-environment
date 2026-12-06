#include "simcrypt/protocol.hpp"

#include <utility>

namespace simcrypt {

const char* messageTypeName(std::uint16_t type) noexcept {
    switch (static_cast<MessageType>(type)) {
        case MessageType::ChannelSetup: return "channel_setup";
        case MessageType::ChannelSetupResponse: return "channel_setup_response";
        case MessageType::ChannelTest: return "channel_test";
        case MessageType::ChannelTestResponse: return "channel_test_response";
        case MessageType::ChannelStatus: return "channel_status";
        case MessageType::ChannelStatusResponse: return "channel_status_response";
        case MessageType::ChannelClose: return "channel_close";
        case MessageType::ChannelCloseResponse: return "channel_close_response";
        case MessageType::ChannelError: return "channel_error";
        case MessageType::ChannelErrorResponse: return "channel_error_response";
        case MessageType::StreamSetup: return "stream_setup";
        case MessageType::StreamSetupResponse: return "stream_setup_response";
        case MessageType::StreamStatus: return "stream_status";
        case MessageType::StreamStatusResponse: return "stream_status_response";
        case MessageType::StreamClose: return "stream_close";
        case MessageType::StreamCloseResponse: return "stream_close_response";
        case MessageType::StreamError: return "stream_error";
        case MessageType::StreamErrorResponse: return "stream_error_response";
        case MessageType::CwProvision: return "CW_provision";
        case MessageType::EcmResponse: return "ECM_response";
    }
    return "unknown";
}

const char* frameErrorName(FrameError error) noexcept {
    switch (error) {
        case FrameError::None: return "none";
        case FrameError::TruncatedHeader: return "truncated_header";
        case FrameError::BadVersion: return "bad_version";
        case FrameError::BadLengthField: return "bad_length_field";
        case FrameError::FrameLengthMismatch: return "frame_length_mismatch";
        case FrameError::TlvTruncated: return "tlv_truncated";
        case FrameError::TlvLengthOverflow: return "tlv_length_overflow";
        case FrameError::TlvAccumulationMismatch:
            return "tlv_accumulation_mismatch";
    }
    return "unknown";
}

const char* authStatusName(AuthStatus status) noexcept {
    switch (status) {
        case AuthStatus::Ok: return "ok";
        case AuthStatus::Missing: return "auth_missing";
        case AuthStatus::Multiple: return "auth_multiple";
        case AuthStatus::BadLength: return "auth_bad_length";
        case AuthStatus::Mismatch: return "auth_mismatch";
    }
    return "unknown";
}

const ParsedTlv* ParsedMessage::findFirst(std::uint16_t tag) const {
    for (const ParsedTlv& tlv : tlvs) {
        if (tlv.type == tag) {
            return &tlv;
        }
    }
    return nullptr;
}

std::vector<const ParsedTlv*> ParsedMessage::findAll(std::uint16_t tag) const {
    std::vector<const ParsedTlv*> matches;
    for (const ParsedTlv& tlv : tlvs) {
        if (tlv.type == tag) {
            matches.push_back(&tlv);
        }
    }
    return matches;
}

bool parseFrame(const Bytes& frame, ParsedMessage& out, FrameError& error) {
    out = ParsedMessage{};
    out.data = frame.data();
    out.size = frame.size();

    if (frame.size() < HEADER_SIZE) {
        error = FrameError::TruncatedHeader;
        return false;
    }

    out.version = frame[0];
    out.type = readBeU16(frame.data() + 1);
    out.message_length = readBeU16(frame.data() + 3);

    if (out.version != PROTOCOL_VERSION) {
        error = FrameError::BadVersion;
        return false;
    }
    if (out.message_length < HEADER_SIZE) {
        error = FrameError::BadLengthField;
        return false;
    }
    if (static_cast<std::size_t>(out.message_length) != frame.size()) {
        error = FrameError::FrameLengthMismatch;
        return false;
    }

    std::size_t position = HEADER_SIZE;
    const std::size_t body_end = frame.size();
    while (position < body_end) {
        if (body_end - position < TLV_HEADER_SIZE) {
            error = FrameError::TlvTruncated;
            return false;
        }

        const std::uint16_t parameter_type = readBeU16(frame.data() + position);
        const std::uint16_t parameter_length =
            readBeU16(frame.data() + position + 2);
        const std::size_t value_available =
            body_end - position - TLV_HEADER_SIZE;

        if (static_cast<std::size_t>(parameter_length) > value_available) {
            error = FrameError::TlvLengthOverflow;
            return false;
        }

        out.tlvs.push_back(
            ParsedTlv{parameter_type, parameter_length, position});
        position += TLV_HEADER_SIZE + parameter_length;
    }

    if (position != body_end) {
        error = FrameError::TlvAccumulationMismatch;
        return false;
    }

    error = FrameError::None;
    return true;
}

AuthStatus verifyAuthentication(const ParsedMessage& message,
                                 const Bytes& hmac_key) {
    const std::vector<const ParsedTlv*> auth_tlvs =
        message.findAll(AUTH_HMAC_SHA256_TAG);
    if (auth_tlvs.empty()) {
        return AuthStatus::Missing;
    }
    if (auth_tlvs.size() > 1) {
        return AuthStatus::Multiple;
    }

    const ParsedTlv& auth_tlv = *auth_tlvs.front();
    if (auth_tlv.length != AUTH_HMAC_SHA256_LENGTH) {
        return AuthStatus::BadLength;
    }

    Bytes signed_region;
    signed_region.reserve(HEADER_SIZE + message.size);
    signed_region.insert(signed_region.end(), message.data,
                         message.data + HEADER_SIZE);
    for (const ParsedTlv& tlv : message.tlvs) {
        if (tlv.type == AUTH_HMAC_SHA256_TAG) {
            continue;
        }
        signed_region.insert(
            signed_region.end(), message.data + tlv.offset,
            message.data + tlv.offset + message.tlvTotalSize(tlv));
    }

    const Bytes expected_mac = hmacSha256(
        hmac_key, signed_region.data(), signed_region.size());
    const std::uint8_t* provided_mac = message.value(auth_tlv);

    if (!constantTimeEqual(expected_mac.data(), provided_mac,
                           AUTH_HMAC_SHA256_LENGTH)) {
        return AuthStatus::Mismatch;
    }
    return AuthStatus::Ok;
}

FrameProbe probeFrameLength(const std::uint8_t* data,
                            std::size_t available,
                            std::size_t& total_length) noexcept {
    total_length = 0;
    if (data == nullptr || available < HEADER_SIZE) {
        return FrameProbe::NeedMoreHeader;
    }
    if (data[0] != PROTOCOL_VERSION) {
        return FrameProbe::InvalidHeader;
    }
    const std::uint16_t declared = readBeU16(data + 3);
    if (declared < HEADER_SIZE) {
        return FrameProbe::InvalidHeader;
    }
    total_length = declared;
    return FrameProbe::Complete;
}

Bytes FrameBuilder::buildUnsigned() const {
    Bytes frame;
    frame.reserve(static_cast<std::size_t>(HEADER_SIZE) + body_.size());
    frame.push_back(PROTOCOL_VERSION);
    appendBeU16(frame, type_);
    appendBeU16(frame, static_cast<std::uint16_t>(HEADER_SIZE + body_.size()));
    frame.insert(frame.end(), body_.begin(), body_.end());
    return frame;
}

Bytes FrameBuilder::buildSigned(const Bytes& hmac_key,
                                std::uint16_t auth_tag) const {
    const std::size_t total_size =
        HEADER_SIZE + body_.size() + TLV_HEADER_SIZE +
        AUTH_HMAC_SHA256_LENGTH;

    Bytes frame;
    frame.reserve(total_size);
    frame.push_back(PROTOCOL_VERSION);
    appendBeU16(frame, type_);
    appendBeU16(frame, static_cast<std::uint16_t>(total_size));
    frame.insert(frame.end(), body_.begin(), body_.end());

    const Bytes mac = hmacSha256(hmac_key, frame);
    appendBeU16(frame, auth_tag);
    appendBeU16(frame, AUTH_HMAC_SHA256_LENGTH);
    frame.insert(frame.end(), mac.begin(), mac.end());
    return frame;
}

namespace {

Bytes buildSignedOrPlain(FrameBuilder& builder, const Bytes& key,
                         bool authenticated) {
    return authenticated ? builder.buildSigned(key) : builder.buildUnsigned();
}

}  // namespace

Bytes buildChannelSetupFrame(std::uint16_t channel_id,
                            std::uint16_t super_cas_id,
                            const Bytes& hmac_key, bool authenticated) {
    FrameBuilder builder(static_cast<std::uint16_t>(MessageType::ChannelSetup));
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmChannelId),
                    channel_id);
    builder.addU16(static_cast<std::uint16_t>(ParameterType::SuperCasId),
                    super_cas_id);
    return buildSignedOrPlain(builder, hmac_key, authenticated);
}

Bytes buildChannelTestFrame(std::uint16_t channel_id, const Bytes& hmac_key,
                            bool authenticated) {
    FrameBuilder builder(static_cast<std::uint16_t>(MessageType::ChannelTest));
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmChannelId),
                    channel_id);
    return buildSignedOrPlain(builder, hmac_key, authenticated);
}

Bytes buildChannelStatusFrame(std::uint16_t channel_id,
                              std::uint16_t channel_status,
                              const Bytes& hmac_key, bool authenticated) {
    FrameBuilder builder(
        static_cast<std::uint16_t>(MessageType::ChannelStatus));
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmChannelId),
                    channel_id);
    builder.addU16(
        static_cast<std::uint16_t>(ParameterType::EcmChannelStatus),
        channel_status);
    return buildSignedOrPlain(builder, hmac_key, authenticated);
}

Bytes buildChannelCloseFrame(std::uint16_t channel_id, const Bytes& hmac_key,
                             bool authenticated) {
    FrameBuilder builder(
        static_cast<std::uint16_t>(MessageType::ChannelClose));
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmChannelId),
                    channel_id);
    return buildSignedOrPlain(builder, hmac_key, authenticated);
}

Bytes buildStreamSetupFrame(std::uint16_t channel_id, std::uint16_t stream_id,
                            std::uint8_t cw_per_msg, const Bytes& hmac_key,
                            bool authenticated) {
    FrameBuilder builder(
        static_cast<std::uint16_t>(MessageType::StreamSetup));
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmChannelId),
                    channel_id);
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmStreamId),
                    stream_id);
    builder.addU8(static_cast<std::uint16_t>(ParameterType::CwPerMsg),
                  cw_per_msg);
    return buildSignedOrPlain(builder, hmac_key, authenticated);
}

Bytes buildStreamStatusFrame(std::uint16_t channel_id, std::uint16_t stream_id,
                             std::uint16_t stream_status,
                             const Bytes& hmac_key, bool authenticated) {
    FrameBuilder builder(
        static_cast<std::uint16_t>(MessageType::StreamStatus));
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmChannelId),
                    channel_id);
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmStreamId),
                    stream_id);
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmStreamStatus),
                   stream_status);
    return buildSignedOrPlain(builder, hmac_key, authenticated);
}

Bytes buildStreamCloseFrame(std::uint16_t channel_id, std::uint16_t stream_id,
                            const Bytes& hmac_key, bool authenticated) {
    FrameBuilder builder(
        static_cast<std::uint16_t>(MessageType::StreamClose));
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmChannelId),
                    channel_id);
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmStreamId),
                    stream_id);
    return buildSignedOrPlain(builder, hmac_key, authenticated);
}

Bytes buildCwProvisionFrame(
    std::uint16_t channel_id, std::uint16_t stream_id, std::uint16_t cp_number,
    const Bytes& access_criteria, std::uint8_t cw_per_msg,
    const std::vector<CwCombination>& combinations, const Bytes& hmac_key,
    bool authenticated) {
    FrameBuilder builder(
        static_cast<std::uint16_t>(MessageType::CwProvision));
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmChannelId),
                    channel_id);
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmStreamId),
                    stream_id);
    builder.addU16(static_cast<std::uint16_t>(ParameterType::CpNumber),
                   cp_number);
    builder.addBytes(
        static_cast<std::uint16_t>(ParameterType::AccessCriteria),
        access_criteria);
    builder.addU8(static_cast<std::uint16_t>(ParameterType::CwPerMsg),
                  cw_per_msg);
    for (const CwCombination& combination : combinations) {
        Bytes carrier;
        carrier.reserve(2 + combination.cw.size());
        appendBeU16(carrier, combination.cp);
        carrier.insert(carrier.end(), combination.cw.begin(),
                       combination.cw.end());
        builder.addBytes(
            static_cast<std::uint16_t>(ParameterType::CpCwCombination),
            carrier);
    }
    return buildSignedOrPlain(builder, hmac_key, authenticated);
}

Bytes buildEcmResponseFrame(std::uint16_t channel_id, std::uint16_t stream_id,
                            const Bytes& ecm_datagram, const Bytes& hmac_key,
                            bool authenticated) {
    FrameBuilder builder(
        static_cast<std::uint16_t>(MessageType::EcmResponse));
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmChannelId),
                    channel_id);
    builder.addU16(static_cast<std::uint16_t>(ParameterType::EcmStreamId),
                    stream_id);
    builder.addBytes(static_cast<std::uint16_t>(ParameterType::EcmDatagram),
                     ecm_datagram);
    return buildSignedOrPlain(builder, hmac_key, authenticated);
}

}  // namespace simcrypt
