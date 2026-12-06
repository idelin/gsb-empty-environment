#include "simcrypt/gateway.hpp"

#include <utility>

namespace simcrypt {

namespace {

using PT = ParameterType;
using MT = MessageType;

struct UniqueU16Result {
    RejectReason error = RejectReason::None;
    std::uint16_t value = 0;
    const ParsedTlv* tlv = nullptr;
};

// Enforces exactly-once presence and the canonical 2-byte length for a
// fixed-width critical parameter. Duplicate TLVs are treated as smuggling.
UniqueU16Result requireUniqueU16(const ParsedMessage& message,
                                 std::uint16_t tag, RejectReason missing,
                                 RejectReason duplicate,
                                 RejectReason bad_length) {
    const std::vector<const ParsedTlv*> matches = message.findAll(tag);
    if (matches.empty()) {
        return {missing, 0, nullptr};
    }
    if (matches.size() > 1) {
        return {duplicate, 0, matches.front()};
    }
    const ParsedTlv* tlv = matches.front();
    if (tlv->length != 2) {
        return {bad_length, 0, tlv};
    }
    return {RejectReason::None, readBeU16(message.value(*tlv)), tlv};
}

RejectReason mapFrameError(FrameError error) noexcept {
    switch (error) {
        case FrameError::TruncatedHeader: return RejectReason::TruncatedFrame;
        case FrameError::BadVersion: return RejectReason::BadVersion;
        case FrameError::BadLengthField: return RejectReason::BadLengthField;
        case FrameError::FrameLengthMismatch:
            return RejectReason::FrameLengthMismatch;
        case FrameError::TlvTruncated: return RejectReason::TlvTruncated;
        case FrameError::TlvLengthOverflow:
            return RejectReason::TlvLengthOverflow;
        case FrameError::TlvAccumulationMismatch:
            return RejectReason::TlvAccumulationMismatch;
        case FrameError::None: break;
    }
    return RejectReason::FrameLengthMismatch;
}

RejectReason mapAuthStatus(AuthStatus status) noexcept {
    switch (status) {
        case AuthStatus::Missing: return RejectReason::AuthMissing;
        case AuthStatus::Multiple: return RejectReason::AuthMultiple;
        case AuthStatus::BadLength: return RejectReason::AuthBadLength;
        case AuthStatus::Mismatch: return RejectReason::AuthMismatch;
        case AuthStatus::Ok: break;
    }
    return RejectReason::AuthMismatch;
}

int circularSignedDistance(std::uint16_t candidate,
                           std::uint16_t baseline) noexcept {
    int distance = static_cast<int>(candidate) - static_cast<int>(baseline);
    if (distance > 32767) {
        distance -= 65536;
    } else if (distance < -32768) {
        distance += 65536;
    }
    return distance;
}

}  // namespace

const char* rejectReasonName(RejectReason reason) noexcept {
    switch (reason) {
        case RejectReason::None: return "none";
        case RejectReason::TruncatedFrame: return "truncated_frame";
        case RejectReason::BadVersion: return "bad_version";
        case RejectReason::BadLengthField: return "bad_length_field";
        case RejectReason::FrameLengthMismatch: return "frame_length_mismatch";
        case RejectReason::TlvTruncated: return "tlv_truncated";
        case RejectReason::TlvLengthOverflow: return "tlv_length_overflow";
        case RejectReason::TlvAccumulationMismatch:
            return "tlv_accumulation_mismatch";
        case RejectReason::AuthMissing: return "auth_missing";
        case RejectReason::AuthMultiple: return "auth_multiple";
        case RejectReason::AuthBadLength: return "auth_bad_length";
        case RejectReason::AuthMismatch: return "auth_mismatch";
        case RejectReason::UnknownMessageType: return "unknown_message_type";
        case RejectReason::MissingChannelId: return "missing_ecm_channel_id";
        case RejectReason::MissingStreamId: return "missing_ecm_stream_id";
        case RejectReason::MissingCpNumber: return "missing_cp_number";
        case RejectReason::MissingAccessCriteria: return "missing_access_criteria";
        case RejectReason::MissingCwPerMsg: return "missing_cw_per_msg";
        case RejectReason::MissingCwCarrier: return "missing_cw_carrier";
        case RejectReason::MissingEcmDatagram: return "missing_ecm_datagram";
        case RejectReason::DuplicateChannelId: return "duplicate_ecm_channel_id";
        case RejectReason::DuplicateStreamId: return "duplicate_ecm_stream_id";
        case RejectReason::DuplicateCpNumber: return "duplicate_cp_number";
        case RejectReason::DuplicateAccessCriteria:
            return "duplicate_access_criteria";
        case RejectReason::DuplicateCwPerMsg: return "duplicate_cw_per_msg";
        case RejectReason::InvalidParameterLength:
            return "invalid_parameter_length";
        case RejectReason::ChannelNotFound: return "channel_not_found";
        case RejectReason::ChannelClosed: return "channel_closed";
        case RejectReason::ChannelAlreadyExists: return "channel_already_exists";
        case RejectReason::StreamNotFound: return "stream_not_found";
        case RejectReason::StreamClosed: return "stream_closed";
        case RejectReason::StreamAlreadyExists: return "stream_already_exists";
        case RejectReason::CpDuplicate: return "cp_duplicate_replay";
        case RejectReason::CpStale: return "cp_stale_old_cycle";
        case RejectReason::CpJumpOutOfWindow: return "cp_jump_out_of_window";
        case RejectReason::CwCountMismatch: return "cw_count_mismatch";
        case RejectReason::CwEmpty: return "cw_empty";
        case RejectReason::CwLengthMismatch: return "cw_length_mismatch";
        case RejectReason::CwCpSequenceMismatch:
            return "cw_cp_sequence_mismatch";
    }
    return "unknown";
}

SecureGateway::SecureGateway(GatewayConfig config)
    : config_(std::move(config)) {}

SecureGateway::SecureGateway(const Bytes& hmac_key, unsigned cp_window) {
    config_.hmac_key = hmac_key;
    config_.cp_window = cp_window;
}

GatewayResult SecureGateway::reject(RejectReason reason, std::string detail,
                                    std::uint16_t message_type) const {
    GatewayResult result;
    result.decision = Decision::Rejected;
    result.reason = reason;
    result.detail = std::move(detail);
    result.message_type = message_type;
    return result;
}

GatewayResult SecureGateway::accept(GatewayResult& result) const {
    result.decision = Decision::Accepted;
    result.reason = RejectReason::None;
    return std::move(result);
}

Bytes SecureGateway::buildChannelResponse(std::uint16_t message_type,
                                           std::uint16_t channel_id,
                                           std::uint16_t status) const {
    FrameBuilder builder(message_type);
    builder.addU16(static_cast<std::uint16_t>(PT::EcmChannelId), channel_id);
    builder.addU16(static_cast<std::uint16_t>(PT::EcmChannelStatus), status);
    if (config_.auth_mode == AuthMode::Disabled) {
        return builder.buildUnsigned();
    }
    return builder.buildSigned(config_.hmac_key);
}

Bytes SecureGateway::buildStreamResponse(std::uint16_t message_type,
                                         std::uint16_t channel_id,
                                         std::uint16_t stream_id,
                                         std::uint16_t status) const {
    FrameBuilder builder(message_type);
    builder.addU16(static_cast<std::uint16_t>(PT::EcmChannelId), channel_id);
    builder.addU16(static_cast<std::uint16_t>(PT::EcmStreamId), stream_id);
    builder.addU16(static_cast<std::uint16_t>(PT::EcmStreamStatus), status);
    if (config_.auth_mode == AuthMode::Disabled) {
        return builder.buildUnsigned();
    }
    return builder.buildSigned(config_.hmac_key);
}

std::uint32_t SecureGateway::streamTombstoneKey(
    std::uint16_t channel_id, std::uint16_t stream_id) noexcept {
    return (static_cast<std::uint32_t>(channel_id) << 16) |
           static_cast<std::uint32_t>(stream_id);
}

void SecureGateway::wipeStreamCws(detail::StreamContext& stream) {
    for (auto& entry : stream.cw_by_cp) {
        if (entry.second) {
            entry.second->wipe();
        }
    }
    stream.cw_by_cp.clear();
}

void SecureGateway::cascadeCloseChannel(detail::ChannelContext& channel) {
    for (auto& entry : channel.streams) {
        wipeStreamCws(*entry.second);
        closed_streams_.erase(
            streamTombstoneKey(channel.channel_id, entry.first));
    }
    channel.streams.clear();
}

void SecureGateway::closeChannel(std::uint16_t channel_id) {
    auto it = channels_.find(channel_id);
    if (it == channels_.end()) {
        return;
    }
    cascadeCloseChannel(*it->second);
    channels_.erase(it);
    closed_channels_.insert(channel_id);
}

void SecureGateway::closeStream(std::uint16_t channel_id,
                               std::uint16_t stream_id) {
    auto channel_it = channels_.find(channel_id);
    if (channel_it == channels_.end()) {
        return;
    }
    auto stream_it = channel_it->second->streams.find(stream_id);
    if (stream_it == channel_it->second->streams.end()) {
        return;
    }
    wipeStreamCws(*stream_it->second);
    channel_it->second->streams.erase(stream_it);
    closed_streams_.insert(streamTombstoneKey(channel_id, stream_id));
}

void SecureGateway::reset() {
    for (auto& entry : channels_) {
        cascadeCloseChannel(*entry.second);
    }
    channels_.clear();
    closed_channels_.clear();
    closed_streams_.clear();
}

bool SecureGateway::hasChannel(std::uint16_t channel_id) const {
    return channels_.find(channel_id) != channels_.end();
}

bool SecureGateway::hasStream(std::uint16_t channel_id,
                              std::uint16_t stream_id) const {
    auto channel_it = channels_.find(channel_id);
    if (channel_it == channels_.end()) {
        return false;
    }
    return channel_it->second->streams.find(stream_id) !=
           channel_it->second->streams.end();
}

std::size_t SecureGateway::channelCount() const {
    return channels_.size();
}

std::size_t SecureGateway::streamCount(std::uint16_t channel_id) const {
    auto channel_it = channels_.find(channel_id);
    if (channel_it == channels_.end()) {
        return 0;
    }
    return channel_it->second->streams.size();
}

std::size_t SecureGateway::retainedCwBytes() const {
    std::size_t total = 0;
    for (const auto& channel_entry : channels_) {
        for (const auto& stream_entry : channel_entry.second->streams) {
            for (const auto& cw_entry : stream_entry.second->cw_by_cp) {
                if (cw_entry.second) {
                    total += cw_entry.second->size();
                }
            }
        }
    }
    return total;
}

bool SecureGateway::lastAcceptedCp(std::uint16_t channel_id,
                                   std::uint16_t stream_id,
                                   std::uint16_t& cp) const {
    auto channel_it = channels_.find(channel_id);
    if (channel_it == channels_.end()) {
        return false;
    }
    auto stream_it = channel_it->second->streams.find(stream_id);
    if (stream_it == channel_it->second->streams.end() ||
        !stream_it->second->cp_window.initialized()) {
        return false;
    }
    cp = stream_it->second->cp_window.lastCp();
    return true;
}

GatewayResult SecureGateway::process(const std::uint8_t* frame,
                                     std::size_t length) {
    return process(Bytes(frame, frame + length));
}

GatewayResult SecureGateway::process(const Bytes& frame) {
    ParsedMessage message;
    FrameError frame_error = FrameError::None;
    if (!parseFrame(frame, message, frame_error)) {
        const std::uint16_t type =
            frame.size() >= HEADER_SIZE ? readBeU16(frame.data() + 1) : 0;
        return reject(mapFrameError(frame_error), frameErrorName(frame_error),
                      type);
    }

    if (config_.auth_mode == AuthMode::Required) {
        const AuthStatus auth = verifyAuthentication(message, config_.hmac_key);
        if (auth != AuthStatus::Ok) {
            return reject(mapAuthStatus(auth), authStatusName(auth),
                          message.type);
        }
    }
    else if (config_.auth_mode == AuthMode::Optional) {
        const AuthStatus auth = verifyAuthentication(message, config_.hmac_key);
        // Absent authentication TLV is allowed in Optional mode; a present
        // but invalid/duplicate/wrong-length tag always fails closed.
        if (auth != AuthStatus::Ok && auth != AuthStatus::Missing) {
            return reject(mapAuthStatus(auth), authStatusName(auth),
                          message.type);
        }
    }

    GatewayResult result;
    result.message_type = message.type;

    switch (static_cast<MT>(message.type)) {
        case MT::ChannelSetup:
            return handleChannelSetup(message, result);
        case MT::ChannelTest:
            return handleChannelTest(message, result);
        case MT::ChannelStatus:
            return handleChannelStatus(message, result);
        case MT::ChannelClose:
            return handleChannelClose(message, result);
        case MT::StreamSetup:
            return handleStreamSetup(message, result);
        case MT::StreamStatus:
            return handleStreamStatus(message, result);
        case MT::StreamClose:
            return handleStreamClose(message, result);
        case MT::CwProvision:
            return handleCwProvision(message, result);
        case MT::EcmResponse:
            return handleEcmResponse(message, result);
        case MT::ChannelSetupResponse:
        case MT::ChannelTestResponse:
        case MT::ChannelStatusResponse:
        case MT::ChannelCloseResponse:
        case MT::StreamSetupResponse:
        case MT::StreamStatusResponse:
        case MT::StreamCloseResponse:
        case MT::ChannelError:
        case MT::ChannelErrorResponse:
        case MT::StreamError:
        case MT::StreamErrorResponse:
            if (config_.strict_message_types) {
                return reject(RejectReason::UnknownMessageType,
                              "response/error message is not a gateway inbound command",
                              message.type);
            }
            return accept(result);
    }

    if (config_.strict_message_types) {
        return reject(RejectReason::UnknownMessageType,
                      "unsupported message type", message.type);
    }
    return accept(result);
}

GatewayResult SecureGateway::handleChannelSetup(const ParsedMessage& message,
                                                GatewayResult& result) {
    const UniqueU16Result channel = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmChannelId),
        RejectReason::MissingChannelId, RejectReason::DuplicateChannelId,
        RejectReason::InvalidParameterLength);
    if (channel.error != RejectReason::None) {
        return reject(channel.error, "ECM_channel_id required exactly once",
                      message.type);
    }
    result.channel_id = channel.value;

    if (channels_.find(channel.value) != channels_.end()) {
        return reject(RejectReason::ChannelAlreadyExists,
                      "channel setup for an active channel", message.type);
    }

    auto context = std::make_unique<detail::ChannelContext>();
    context->channel_id = channel.value;
    if (const ParsedTlv* super_cas =
            message.findFirst(static_cast<std::uint16_t>(PT::SuperCasId));
        super_cas != nullptr && super_cas->length == 2) {
        context->super_cas_id = readBeU16(message.value(*super_cas));
    }

    closed_channels_.erase(channel.value);
    channels_.emplace(channel.value, std::move(context));

    result.response_frame = buildChannelResponse(
        static_cast<std::uint16_t>(MT::ChannelSetupResponse), channel.value,
        static_cast<std::uint16_t>(SimulCryptStatus::Ok));
    return accept(result);
}

GatewayResult SecureGateway::handleChannelTest(const ParsedMessage& message,
                                               GatewayResult& result) {
    const UniqueU16Result channel = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmChannelId),
        RejectReason::MissingChannelId, RejectReason::DuplicateChannelId,
        RejectReason::InvalidParameterLength);
    if (channel.error != RejectReason::None) {
        return reject(channel.error, "ECM_channel_id required exactly once",
                      message.type);
    }
    result.channel_id = channel.value;

    if (channels_.find(channel.value) == channels_.end()) {
        return reject(closed_channels_.count(channel.value) != 0
                          ? RejectReason::ChannelClosed
                          : RejectReason::ChannelNotFound,
                      "channel_test for unknown channel", message.type);
    }

    result.response_frame = buildChannelResponse(
        static_cast<std::uint16_t>(MT::ChannelTestResponse), channel.value,
        static_cast<std::uint16_t>(SimulCryptStatus::Ok));
    return accept(result);
}

GatewayResult SecureGateway::handleChannelStatus(const ParsedMessage& message,
                                                 GatewayResult& result) {
    const UniqueU16Result channel = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmChannelId),
        RejectReason::MissingChannelId, RejectReason::DuplicateChannelId,
        RejectReason::InvalidParameterLength);
    if (channel.error != RejectReason::None) {
        return reject(channel.error, "ECM_channel_id required exactly once",
                      message.type);
    }
    result.channel_id = channel.value;

    if (channels_.find(channel.value) == channels_.end()) {
        return reject(closed_channels_.count(channel.value) != 0
                          ? RejectReason::ChannelClosed
                          : RejectReason::ChannelNotFound,
                      "channel_status for unknown channel", message.type);
    }

    result.response_frame = buildChannelResponse(
        static_cast<std::uint16_t>(MT::ChannelStatusResponse), channel.value,
        static_cast<std::uint16_t>(SimulCryptStatus::Ok));
    return accept(result);
}

GatewayResult SecureGateway::handleChannelClose(const ParsedMessage& message,
                                                GatewayResult& result) {
    const UniqueU16Result channel = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmChannelId),
        RejectReason::MissingChannelId, RejectReason::DuplicateChannelId,
        RejectReason::InvalidParameterLength);
    if (channel.error != RejectReason::None) {
        return reject(channel.error, "ECM_channel_id required exactly once",
                      message.type);
    }
    result.channel_id = channel.value;

    auto it = channels_.find(channel.value);
    if (it == channels_.end()) {
        return reject(closed_channels_.count(channel.value) != 0
                          ? RejectReason::ChannelClosed
                          : RejectReason::ChannelNotFound,
                      "channel_close for unknown channel", message.type);
    }

    // Cascade: destroy every stream context and wipe all retained CW memory.
    cascadeCloseChannel(*it->second);
    channels_.erase(it);
    closed_channels_.insert(channel.value);

    result.response_frame = buildChannelResponse(
        static_cast<std::uint16_t>(MT::ChannelCloseResponse), channel.value,
        static_cast<std::uint16_t>(SimulCryptStatus::Ok));
    return accept(result);
}

GatewayResult SecureGateway::handleStreamSetup(const ParsedMessage& message,
                                                GatewayResult& result) {
    const UniqueU16Result channel = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmChannelId),
        RejectReason::MissingChannelId, RejectReason::DuplicateChannelId,
        RejectReason::InvalidParameterLength);
    if (channel.error != RejectReason::None) {
        return reject(channel.error, "ECM_channel_id required exactly once",
                      message.type);
    }
    const UniqueU16Result stream = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmStreamId),
        RejectReason::MissingStreamId, RejectReason::DuplicateStreamId,
        RejectReason::InvalidParameterLength);
    if (stream.error != RejectReason::None) {
        return reject(stream.error, "ECM_stream_id required exactly once",
                      message.type);
    }
    result.channel_id = channel.value;
    result.stream_id = stream.value;

    auto channel_it = channels_.find(channel.value);
    if (channel_it == channels_.end()) {
        return reject(closed_channels_.count(channel.value) != 0
                          ? RejectReason::ChannelClosed
                          : RejectReason::ChannelNotFound,
                      "stream_setup requires an established ECM_channel_id",
                      message.type);
    }

    detail::ChannelContext& channel_context = *channel_it->second;
    if (channel_context.streams.find(stream.value) !=
        channel_context.streams.end()) {
        return reject(RejectReason::StreamAlreadyExists,
                      "stream_setup for an active stream", message.type);
    }

    closed_streams_.erase(
        streamTombstoneKey(channel.value, stream.value));

    auto context =
        std::make_unique<detail::StreamContext>(stream.value, config_.cp_window);
    if (const ParsedTlv* cw_per_msg =
            message.findFirst(static_cast<std::uint16_t>(PT::CwPerMsg));
        cw_per_msg != nullptr && cw_per_msg->length == 1) {
        context->negotiated_cw_per_msg = message.value(*cw_per_msg)[0];
    }
    channel_context.streams.emplace(stream.value, std::move(context));

    result.response_frame = buildStreamResponse(
        static_cast<std::uint16_t>(MT::StreamSetupResponse), channel.value,
        stream.value, static_cast<std::uint16_t>(SimulCryptStatus::Ok));
    return accept(result);
}

GatewayResult SecureGateway::handleStreamStatus(const ParsedMessage& message,
                                                GatewayResult& result) {
    const UniqueU16Result channel = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmChannelId),
        RejectReason::MissingChannelId, RejectReason::DuplicateChannelId,
        RejectReason::InvalidParameterLength);
    if (channel.error != RejectReason::None) {
        return reject(channel.error, "ECM_channel_id required exactly once",
                      message.type);
    }
    const UniqueU16Result stream = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmStreamId),
        RejectReason::MissingStreamId, RejectReason::DuplicateStreamId,
        RejectReason::InvalidParameterLength);
    if (stream.error != RejectReason::None) {
        return reject(stream.error, "ECM_stream_id required exactly once",
                      message.type);
    }
    result.channel_id = channel.value;
    result.stream_id = stream.value;

    auto channel_it = channels_.find(channel.value);
    if (channel_it == channels_.end()) {
        return reject(closed_channels_.count(channel.value) != 0
                          ? RejectReason::ChannelClosed
                          : RejectReason::ChannelNotFound,
                      "stream_status for unknown channel", message.type);
    }
    if (channel_it->second->streams.find(stream.value) ==
        channel_it->second->streams.end()) {
        return reject(
            closed_streams_.count(streamTombstoneKey(channel.value,
                                                       stream.value)) != 0
                ? RejectReason::StreamClosed
                : RejectReason::StreamNotFound,
            "stream_status for unknown stream", message.type);
    }

    result.response_frame = buildStreamResponse(
        static_cast<std::uint16_t>(MT::StreamStatusResponse), channel.value,
        stream.value, static_cast<std::uint16_t>(SimulCryptStatus::Ok));
    return accept(result);
}

GatewayResult SecureGateway::handleStreamClose(const ParsedMessage& message,
                                               GatewayResult& result) {
    const UniqueU16Result channel = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmChannelId),
        RejectReason::MissingChannelId, RejectReason::DuplicateChannelId,
        RejectReason::InvalidParameterLength);
    if (channel.error != RejectReason::None) {
        return reject(channel.error, "ECM_channel_id required exactly once",
                      message.type);
    }
    const UniqueU16Result stream = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmStreamId),
        RejectReason::MissingStreamId, RejectReason::DuplicateStreamId,
        RejectReason::InvalidParameterLength);
    if (stream.error != RejectReason::None) {
        return reject(stream.error, "ECM_stream_id required exactly once",
                      message.type);
    }
    result.channel_id = channel.value;
    result.stream_id = stream.value;

    auto channel_it = channels_.find(channel.value);
    if (channel_it == channels_.end()) {
        return reject(closed_channels_.count(channel.value) != 0
                          ? RejectReason::ChannelClosed
                          : RejectReason::ChannelNotFound,
                      "stream_close for unknown channel", message.type);
    }

    auto stream_it = channel_it->second->streams.find(stream.value);
    if (stream_it == channel_it->second->streams.end()) {
        return reject(
            closed_streams_.count(streamTombstoneKey(channel.value,
                                                       stream.value)) != 0
                ? RejectReason::StreamClosed
                : RejectReason::StreamNotFound,
            "stream_close for unknown stream", message.type);
    }

    wipeStreamCws(*stream_it->second);
    channel_it->second->streams.erase(stream_it);
    closed_streams_.insert(streamTombstoneKey(channel.value, stream.value));

    result.response_frame = buildStreamResponse(
        static_cast<std::uint16_t>(MT::StreamCloseResponse), channel.value,
        stream.value, static_cast<std::uint16_t>(SimulCryptStatus::Ok));
    return accept(result);
}

GatewayResult SecureGateway::handleCwProvision(const ParsedMessage& message,
                                                GatewayResult& result) {
    const UniqueU16Result channel = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmChannelId),
        RejectReason::MissingChannelId, RejectReason::DuplicateChannelId,
        RejectReason::InvalidParameterLength);
    if (channel.error != RejectReason::None) {
        return reject(channel.error, "ECM_channel_id required exactly once",
                      message.type);
    }
    const UniqueU16Result stream = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmStreamId),
        RejectReason::MissingStreamId, RejectReason::DuplicateStreamId,
        RejectReason::InvalidParameterLength);
    if (stream.error != RejectReason::None) {
        return reject(stream.error, "ECM_stream_id required exactly once",
                      message.type);
    }
    const UniqueU16Result cp = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::CpNumber),
        RejectReason::MissingCpNumber, RejectReason::DuplicateCpNumber,
        RejectReason::InvalidParameterLength);
    if (cp.error != RejectReason::None) {
        return reject(cp.error, "CP_number required exactly once",
                      message.type);
    }
    result.channel_id = channel.value;
    result.stream_id = stream.value;
    result.cp_number = cp.value;

    const std::vector<const ParsedTlv*> access_criteria =
        message.findAll(static_cast<std::uint16_t>(PT::AccessCriteria));
    if (config_.require_access_criteria && access_criteria.empty()) {
        return reject(RejectReason::MissingAccessCriteria,
                      "access_criteria required in CW_provision",
                      message.type);
    }
    if (access_criteria.size() > 1) {
        return reject(RejectReason::DuplicateAccessCriteria,
                      "duplicate access_criteria TLV shadowing",
                      message.type);
    }

    const std::vector<const ParsedTlv*> cw_per_msg_tlvs =
        message.findAll(static_cast<std::uint16_t>(PT::CwPerMsg));
    std::uint8_t cw_per_msg = 0;
    if (!cw_per_msg_tlvs.empty()) {
        if (cw_per_msg_tlvs.size() > 1) {
            return reject(RejectReason::DuplicateCwPerMsg,
                          "duplicate CW_per_msg TLV", message.type);
        }
        if (cw_per_msg_tlvs.front()->length != 1) {
            return reject(RejectReason::InvalidParameterLength,
                          "CW_per_msg must be one byte", message.type);
        }
        cw_per_msg = message.value(*cw_per_msg_tlvs.front())[0];
    }

    // Invariant 1: the stream must be attached to an established, open channel.
    auto channel_it = channels_.find(channel.value);
    if (channel_it == channels_.end()) {
        return reject(closed_channels_.count(channel.value) != 0
                          ? RejectReason::ChannelClosed
                          : RejectReason::ChannelNotFound,
                      "CW_provision without an established ECM_channel_id",
                      message.type);
    }
    detail::ChannelContext& channel_context = *channel_it->second;
    auto stream_it = channel_context.streams.find(stream.value);
    if (stream_it == channel_context.streams.end()) {
        return reject(
            closed_streams_.count(streamTombstoneKey(channel.value,
                                                       stream.value)) != 0
                ? RejectReason::StreamClosed
                : RejectReason::StreamNotFound,
            "CW_provision without an established ECM_stream_id", message.type);
    }
    detail::StreamContext& stream_context = *stream_it->second;

    if (cw_per_msg == 0) {
        if (config_.require_cw_per_msg_in_provision) {
            return reject(RejectReason::MissingCwPerMsg,
                          "CW_provision must carry CW_per_msg", message.type);
        }
        cw_per_msg = stream_context.negotiated_cw_per_msg;
        if (cw_per_msg == 0) {
            return reject(RejectReason::MissingCwPerMsg,
                           "no CW_per_msg negotiated for the stream",
                           message.type);
        }
    }

    // Collect and validate every CP_CW_combination (the CW encryption carriers).
    struct CwItem {
        std::uint16_t cp;
        const std::uint8_t* cw;
        std::size_t cw_length;
    };
    const std::vector<const ParsedTlv*> carrier_tlvs =
        message.findAll(static_cast<std::uint16_t>(PT::CpCwCombination));
    if (carrier_tlvs.empty()) {
        return reject(RejectReason::MissingCwCarrier,
                      "CW_provision has no CP_CW_combination TLV",
                      message.type);
    }

    std::vector<CwItem> items;
    items.reserve(carrier_tlvs.size());
    for (const ParsedTlv* carrier_tlv : carrier_tlvs) {
        // value = u16 CP + CW; a zero-length CW is rejected.
        if (carrier_tlv->length < 3) {
            return reject(RejectReason::CwEmpty,
                          "CP_CW_combination carries a zero-length CW",
                          message.type);
        }
        const std::uint8_t* value = message.value(*carrier_tlv);
        const std::uint16_t combination_cp = readBeU16(value);
        const std::size_t cw_length =
            static_cast<std::size_t>(carrier_tlv->length) - 2;
        if (cw_length == 0) {
            return reject(RejectReason::CwEmpty,
                          "CP_CW_combination carries a zero-length CW",
                          message.type);
        }
        if (config_.expected_cw_length != 0 &&
            cw_length != static_cast<std::size_t>(config_.expected_cw_length)) {
            return reject(RejectReason::CwLengthMismatch,
                          "CW length does not match gateway policy",
                          message.type);
        }
        items.push_back({combination_cp, value + 2, cw_length});
    }

    // Invariant 2 (count part): carrier count must equal CW_per_msg.
    if (items.size() != static_cast<std::size_t>(cw_per_msg)) {
        return reject(RejectReason::CwCountMismatch,
                      "number of CW carriers does not match CW_per_msg",
                      message.type);
    }

    if (config_.enforce_contiguous_cw_cps) {
        for (std::size_t i = 0; i < items.size(); ++i) {
            const std::uint16_t expected_combination_cp =
                static_cast<std::uint16_t>(
                    cp.value + static_cast<std::uint16_t>(i));
            if (items[i].cp != expected_combination_cp) {
                return reject(RejectReason::CwCpSequenceMismatch,
                              "CP_CW_combination CP sequence is not contiguous "
                              "from CP_number",
                              message.type);
            }
        }
    }

    // Invariant 2 (replay part): non-mutating window evaluation first.
    const CpVerdict cp_verdict = stream_context.cp_window.evaluate(cp.value);
    switch (cp_verdict) {
        case CpVerdict::First:
        case CpVerdict::New:
            break;
        case CpVerdict::Duplicate:
            return reject(RejectReason::CpDuplicate,
                          "duplicate CP_number within replay window",
                          message.type);
        case CpVerdict::Stale:
            return reject(RejectReason::CpStale,
                          "stale CP_number from an old crypto period",
                          message.type);
        case CpVerdict::Jump:
            return reject(RejectReason::CpJumpOutOfWindow,
                          "CP_number leap exceeds the wrap window",
                          message.type);
    }

    // All checks passed: advance the window and retain the validated CWs.
    stream_context.cp_window.commit(cp.value);

    for (const CwItem& item : items) {
        auto buffer = std::make_shared<SecureBuffer>(item.cw, item.cw_length);
        auto existing = stream_context.cw_by_cp.find(item.cp);
        if (existing != stream_context.cw_by_cp.end()) {
            // Rotation for an overlapping future CP: erase the old material.
            if (existing->second) {
                existing->second->wipe();
            }
            existing->second = buffer;
        } else {
            stream_context.cw_by_cp.emplace(item.cp, buffer);
        }
        result.cw_deliveries.push_back(CwDelivery{item.cp, buffer});
    }

    // Drop retained CW material that has fallen behind the CP window.
    for (auto cw_it = stream_context.cw_by_cp.begin();
         cw_it != stream_context.cw_by_cp.end();) {
        const int distance =
            circularSignedDistance(cw_it->first,
                                   stream_context.cp_window.lastCp());
        if (distance < -static_cast<int>(config_.cp_window)) {
            if (cw_it->second) {
                cw_it->second->wipe();
            }
            cw_it = stream_context.cw_by_cp.erase(cw_it);
        } else {
            ++cw_it;
        }
    }

    return accept(result);
}

GatewayResult SecureGateway::handleEcmResponse(const ParsedMessage& message,
                                               GatewayResult& result) {
    const UniqueU16Result channel = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmChannelId),
        RejectReason::MissingChannelId, RejectReason::DuplicateChannelId,
        RejectReason::InvalidParameterLength);
    if (channel.error != RejectReason::None) {
        return reject(channel.error, "ECM_channel_id required exactly once",
                      message.type);
    }
    const UniqueU16Result stream = requireUniqueU16(
        message, static_cast<std::uint16_t>(PT::EcmStreamId),
        RejectReason::MissingStreamId, RejectReason::DuplicateStreamId,
        RejectReason::InvalidParameterLength);
    if (stream.error != RejectReason::None) {
        return reject(stream.error, "ECM_stream_id required exactly once",
                      message.type);
    }
    result.channel_id = channel.value;
    result.stream_id = stream.value;

    const ParsedTlv* ecm =
        message.findFirst(static_cast<std::uint16_t>(PT::EcmDatagram));
    if (ecm == nullptr || ecm->length == 0) {
        return reject(RejectReason::MissingEcmDatagram,
                      "ECM_response requires a non-empty ECM_datagram",
                      message.type);
    }

    auto channel_it = channels_.find(channel.value);
    if (channel_it == channels_.end()) {
        return reject(closed_channels_.count(channel.value) != 0
                          ? RejectReason::ChannelClosed
                          : RejectReason::ChannelNotFound,
                      "ECM_response without an established channel",
                      message.type);
    }
    if (channel_it->second->streams.find(stream.value) ==
        channel_it->second->streams.end()) {
        return reject(RejectReason::StreamNotFound,
                      "ECM_response without an established stream",
                      message.type);
    }

    const std::uint8_t* ecm_value = message.value(*ecm);
    result.ecm_datagram.assign(ecm_value, ecm_value + ecm->length);
    return accept(result);
}

}  // namespace simcrypt
