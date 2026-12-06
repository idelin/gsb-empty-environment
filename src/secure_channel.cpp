#include "rail50159/secure_channel.hpp"

#include <stdexcept>
#include <utility>

namespace rail50159 {

SecureChannel::SecureChannel(ChannelConfig config)
    : config_(std::move(config)),
      codec_(config_.pre_shared_key),
      receive_window_(config_.receive_window_size, config_.initial_sequence),
      timing_(TimingPolicy{config_.t_max_us, config_.clock_skew_us}) {
    if (config_.pre_shared_key.size() < config_.minimum_key_bytes) {
        throw std::invalid_argument("pre_shared_key must contain at least minimum_key_bytes");
    }
    if (config_.t_max_us == 0U) {
        throw std::invalid_argument("t_max_us must be non-zero");
    }
    if (!config_.clock) {
        config_.clock = std::make_shared<SteadyClock>();
    }
    if (!config_.nonce_source) {
        config_.nonce_source = std::make_shared<SystemNonceSource>();
    }
}

const ChannelConfig& SecureChannel::config() const noexcept {
    return config_;
}

ChannelState SecureChannel::state() const noexcept {
    return state_;
}

std::uint32_t SecureChannel::connectionInstance() const {
    return connection_instance_.value_or(0U);
}

std::uint32_t SecureChannel::localEtcsId() const noexcept {
    return config_.local_etcs_id;
}

std::uint32_t SecureChannel::peerEtcsId() const noexcept {
    return config_.peer_etcs_id;
}

std::uint32_t SecureChannel::nextDataSequence() const noexcept {
    return tx_sequence_;
}

const SequenceWindow& SecureChannel::receiveWindow() const noexcept {
    return receive_window_;
}

std::uint64_t SecureChannel::nowMicroseconds() const {
    return config_.clock->nowMicroseconds();
}

ReceiveResult SecureChannel::reject(ErrorCode code, std::string detail, FrameType type) const {
    ReceiveResult result;
    result.code = code;
    result.detail = detail.empty() ? errorText(code) : std::move(detail);
    result.state = state_;
    result.frame_type = type;
    return result;
}

std::uint64_t SecureChannel::nextNonce() {
    return config_.nonce_source->next();
}

std::uint32_t SecureChannel::nextConnectionInstance() {
    return static_cast<std::uint32_t>(nextNonce());
}

std::uint64_t SecureChannel::issueTimestamp() {
    const std::uint64_t current = nowMicroseconds();
    if (!has_issued_timestamp_ || current > last_issued_timestamp_) {
        last_issued_timestamp_ = current;
    } else {
        last_issued_timestamp_ = last_issued_timestamp_ + 1U;
    }
    has_issued_timestamp_ = true;
    return last_issued_timestamp_;
}

Bytes SecureChannel::sealFrame(FrameType type, std::uint32_t sequence, const Bytes& payload,
                               std::uint64_t nonce) {
    SecurityHeader header;
    header.type = type;
    header.sequence = sequence;
    header.sender_etcs_id = config_.local_etcs_id;
    header.receiver_etcs_id = config_.peer_etcs_id;
    header.connection_instance = connection_instance_.value_or(0U);
    header.local_timestamp_us = issueTimestamp();
    header.echo_timestamp_us = has_peer_timestamp_ ? last_peer_timestamp_ : 0U;
    header.nonce = nonce;

    Bytes wire = codec_.seal(header, payload);
    recordSentTimestamp(header.local_timestamp_us, sequence);
    return wire;
}

ErrorCode SecureChannel::validateDirection(const SecurityHeader& header) const {
    if (header.sender_etcs_id == config_.local_etcs_id) {
        return ErrorCode::ReflectionDetected;
    }
    if (header.sender_etcs_id != config_.peer_etcs_id) {
        return ErrorCode::SenderIdMismatch;
    }
    if (header.receiver_etcs_id != config_.local_etcs_id) {
        return ErrorCode::ReceiverIdMismatch;
    }
    return ErrorCode::Ok;
}

TimingDecision SecureChannel::validateTiming(const SecurityHeader& header) const {
    return timing_.evaluate(nowMicroseconds(), header.local_timestamp_us,
                            header.echo_timestamp_us, sent_timestamps_);
}

void SecureChannel::rememberPeerTimestamp(std::uint64_t timestamp) {
    if (!has_peer_timestamp_ || timestamp > last_peer_timestamp_) {
        last_peer_timestamp_ = timestamp;
        has_peer_timestamp_ = true;
    }
}

void SecureChannel::recordSentTimestamp(std::uint64_t timestamp, std::uint32_t sequence) {
    pruneSentTimestamps(nowMicroseconds());
    sent_timestamps_.emplace(timestamp, sequence);
}

void SecureChannel::pruneSentTimestamps(std::uint64_t now_us) {
    for (auto iterator = sent_timestamps_.begin(); iterator != sent_timestamps_.end();) {
        if (iterator->first <= now_us && now_us - iterator->first > config_.t_max_us) {
            iterator = sent_timestamps_.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

Bytes SecureChannel::startHandshake() {
    if (state_ != ChannelState::Idle) {
        throw std::logic_error("startHandshake requires an Idle channel");
    }

    connection_instance_ = config_.connection_instance.value_or(nextConnectionInstance());
    pending_client_nonce_ = nextNonce();
    state_ = ChannelState::Handshaking;

    const Bytes payload = encodeHelloPayload(pending_client_nonce_);
    return sealFrame(FrameType::Hello, 0U, payload, pending_client_nonce_);
}

Bytes SecureChannel::sendData(const Bytes& payload) {
    if (state_ != ChannelState::Connected) {
        throw std::logic_error("sendData requires a Connected channel");
    }
    const std::uint32_t sequence = tx_sequence_++;
    return sealFrame(FrameType::Data, sequence, payload, 0U);
}

Bytes SecureChannel::sendData(const std::string& payload) {
    return sendData(bytesFromString(payload));
}

Bytes SecureChannel::requestClose() {
    if (state_ != ChannelState::Connected) {
        throw std::logic_error("requestClose requires a Connected channel");
    }
    close_nonce_ = nextNonce();
    state_ = ChannelState::Closing;
    const Bytes payload = encodeConfirmPayload(close_nonce_);
    return sealFrame(FrameType::CloseRequest, 0U, payload, close_nonce_);
}

ReceiveResult SecureChannel::receive(const Bytes& wire) {
    ReceiveResult result;
    result.state = state_;

    DecodedFrame decoded;
    const ErrorCode open_code = codec_.open(wire, decoded);
    if (open_code != ErrorCode::Ok) {
        return reject(open_code, errorText(open_code), FrameType::Data);
    }

    const SecurityHeader& header = decoded.header;
    result.frame_type = header.type;

    const ErrorCode direction_code = validateDirection(header);
    if (direction_code != ErrorCode::Ok) {
        return reject(direction_code, errorText(direction_code), header.type);
    }

    const TimingDecision timing = validateTiming(header);
    if (timing.code != ErrorCode::Ok) {
        return reject(timing.code, errorText(timing.code), header.type);
    }

    if (state_ == ChannelState::Idle) {
        if (!(config_.role == ChannelRole::Responder && header.type == FrameType::Hello)) {
            return reject(ErrorCode::HandshakeStateInvalid,
                          "idle channel only accepts an authenticated Hello", header.type);
        }
    } else if (!connection_instance_ ||
               header.connection_instance != *connection_instance_) {
        return reject(ErrorCode::ConnectionMismatch, "connection instance does not match",
                      header.type);
    }

    if (state_ == ChannelState::Closed) {
        return reject(ErrorCode::ChannelClosed, "channel is closed", header.type);
    }

    rememberPeerTimestamp(header.local_timestamp_us);

    ReceiveResult handled;
    switch (header.type) {
        case FrameType::Hello:
            handled = handleHello(decoded);
            break;
        case FrameType::HelloAck:
            handled = handleHelloAck(decoded);
            break;
        case FrameType::HandshakeConfirm:
            handled = handleConfirm(decoded);
            break;
        case FrameType::Data:
            handled = handleData(decoded);
            break;
        case FrameType::Ack:
            handled = handleAck(decoded);
            break;
        case FrameType::CloseRequest:
            handled = handleCloseRequest(decoded);
            break;
        case FrameType::CloseAck:
            handled = handleCloseAck(decoded);
            break;
    }

    handled.state = state_;
    handled.frame_type = header.type;
    handled.round_trip_us = timing.round_trip_us;
    return handled;
}

ReceiveResult SecureChannel::handleHello(const DecodedFrame& frame) {
    const SecurityHeader& header = frame.header;

    std::uint64_t client_nonce = 0;
    const ErrorCode payload_code = decodeHelloPayload(frame.payload, client_nonce);
    if (payload_code != ErrorCode::Ok) {
        return reject(payload_code, errorText(payload_code), header.type);
    }
    if (client_nonce != header.nonce) {
        return reject(ErrorCode::HandshakeNonceMismatch,
                      "Hello header nonce and payload nonce differ", header.type);
    }

    if (state_ == ChannelState::Handshaking) {
        if (connection_instance_ && header.connection_instance == *connection_instance_ &&
            pending_client_nonce_ == client_nonce && !last_hello_reply_.empty()) {
            ReceiveResult result;
            result.code = ErrorCode::Ok;
            result.detail = "duplicate Hello re-answered";
            result.has_reply = true;
            result.reply = last_hello_reply_;
            return result;
        }
        return reject(ErrorCode::HandshakeStateInvalid,
                      "Hello conflicts with an in-progress handshake", header.type);
    }
    if (state_ != ChannelState::Idle || config_.role != ChannelRole::Responder) {
        return reject(ErrorCode::HandshakeStateInvalid,
                      "Hello is only accepted by an idle responder", header.type);
    }

    connection_instance_ = header.connection_instance;
    pending_client_nonce_ = client_nonce;
    const std::uint64_t server_nonce = nextNonce();
    pending_server_nonce_ = server_nonce;

    const Bytes ack_payload = encodeHelloAckPayload(server_nonce, client_nonce);
    Bytes reply = sealFrame(FrameType::HelloAck, 0U, ack_payload, server_nonce);
    last_hello_reply_ = reply;
    state_ = ChannelState::Handshaking;

    ReceiveResult result;
    result.code = ErrorCode::Ok;
    result.detail = "Hello verified; HelloAck generated";
    result.has_reply = true;
    result.reply = std::move(reply);
    return result;
}

ReceiveResult SecureChannel::handleHelloAck(const DecodedFrame& frame) {
    const SecurityHeader& header = frame.header;
    if (state_ != ChannelState::Handshaking) {
        return reject(ErrorCode::HandshakeStateInvalid, "HelloAck outside handshake",
                      header.type);
    }

    std::uint64_t server_nonce = 0;
    std::uint64_t client_nonce_echo = 0;
    const ErrorCode payload_code =
        decodeHelloAckPayload(frame.payload, server_nonce, client_nonce_echo);
    if (payload_code != ErrorCode::Ok) {
        return reject(payload_code, errorText(payload_code), header.type);
    }
    if (client_nonce_echo != pending_client_nonce_) {
        return reject(ErrorCode::HandshakeNonceMismatch,
                      "HelloAck did not echo the initiator nonce", header.type);
    }
    if (server_nonce != header.nonce) {
        return reject(ErrorCode::HandshakeNonceMismatch,
                      "HelloAck header and payload server nonce differ", header.type);
    }

    pending_server_nonce_ = server_nonce;
    const Bytes confirm_payload = encodeConfirmPayload(server_nonce);
    Bytes reply = sealFrame(FrameType::HandshakeConfirm, 0U, confirm_payload, server_nonce);
    state_ = ChannelState::Connected;

    ReceiveResult result;
    result.code = ErrorCode::Ok;
    result.detail = "HelloAck nonces verified; HandshakeConfirm generated";
    result.has_reply = true;
    result.reply = std::move(reply);
    return result;
}

ReceiveResult SecureChannel::handleConfirm(const DecodedFrame& frame) {
    const SecurityHeader& header = frame.header;
    if (state_ != ChannelState::Handshaking) {
        return reject(ErrorCode::HandshakeStateInvalid, "Confirm outside handshake",
                      header.type);
    }

    std::uint64_t server_nonce_echo = 0;
    const ErrorCode payload_code = decodeConfirmPayload(frame.payload, server_nonce_echo);
    if (payload_code != ErrorCode::Ok) {
        return reject(payload_code, errorText(payload_code), header.type);
    }
    if (server_nonce_echo != pending_server_nonce_ || header.nonce != pending_server_nonce_) {
        return reject(ErrorCode::HandshakeNonceMismatch,
                      "HandshakeConfirm did not echo the responder nonce", header.type);
    }

    state_ = ChannelState::Connected;
    ReceiveResult result;
    result.code = ErrorCode::Ok;
    result.detail = "Handshake confirmed";
    return result;
}

ReceiveResult SecureChannel::handleData(const DecodedFrame& frame) {
    const SecurityHeader& header = frame.header;
    if (state_ != ChannelState::Connected) {
        return reject(ErrorCode::ChannelNotConnected, "Data accepted only while connected",
                      header.type);
    }

    const SequenceWindow::Check sequence_check = receive_window_.checkAndMark(header.sequence);
    if (sequence_check.code != ErrorCode::Ok) {
        return reject(sequence_check.code, errorText(sequence_check.code), header.type);
    }

    ReceiveResult result;
    result.code = ErrorCode::Ok;
    result.detail = "Data frame accepted by sequence window";
    result.data_accepted = true;
    result.accepted_sequence = header.sequence;
    result.payload = frame.payload;

    const Bytes ack_payload = encodeAckPayload(header.sequence);
    Bytes ack = sealFrame(FrameType::Ack, 0U, ack_payload, 0U);
    result.has_reply = true;
    result.reply = std::move(ack);
    result.acknowledged_sequence = header.sequence;
    return result;
}

ReceiveResult SecureChannel::handleAck(const DecodedFrame& frame) {
    const SecurityHeader& header = frame.header;
    if (state_ != ChannelState::Connected) {
        return reject(ErrorCode::ChannelNotConnected, "Ack accepted only while connected",
                      header.type);
    }

    std::uint32_t acknowledged_sequence = 0;
    const ErrorCode payload_code = decodeAckPayload(frame.payload, acknowledged_sequence);
    if (payload_code != ErrorCode::Ok) {
        return reject(payload_code, errorText(payload_code), header.type);
    }

    ReceiveResult result;
    result.code = ErrorCode::Ok;
    result.detail = "Acknowledgment processed";
    result.acknowledged_sequence = acknowledged_sequence;
    return result;
}

ReceiveResult SecureChannel::handleCloseRequest(const DecodedFrame& frame) {
    const SecurityHeader& header = frame.header;
    if (state_ != ChannelState::Connected) {
        return reject(ErrorCode::CloseStateInvalid, "CloseRequest accepted only while connected",
                      header.type);
    }

    const std::uint64_t close_nonce = header.nonce;
    const Bytes close_ack_payload = encodeConfirmPayload(close_nonce);
    Bytes reply = sealFrame(FrameType::CloseAck, 0U, close_ack_payload, close_nonce);
    state_ = ChannelState::Closed;

    ReceiveResult result;
    result.code = ErrorCode::Ok;
    result.detail = "Close request verified; CloseAck generated";
    result.has_reply = true;
    result.reply = std::move(reply);
    return result;
}

ReceiveResult SecureChannel::handleCloseAck(const DecodedFrame& frame) {
    const SecurityHeader& header = frame.header;
    if (state_ != ChannelState::Closing) {
        return reject(ErrorCode::CloseStateInvalid, "CloseAck outside close pending state",
                      header.type);
    }

    std::uint64_t close_nonce_echo = 0;
    const ErrorCode payload_code = decodeConfirmPayload(frame.payload, close_nonce_echo);
    if (payload_code != ErrorCode::Ok) {
        return reject(payload_code, errorText(payload_code), header.type);
    }
    if (close_nonce_echo != close_nonce_ || header.nonce != close_nonce_) {
        return reject(ErrorCode::CloseNonceMismatch, "CloseAck did not echo close nonce",
                      header.type);
    }

    state_ = ChannelState::Closed;
    ReceiveResult result;
    result.code = ErrorCode::Ok;
    result.detail = "Close acknowledgment verified; channel closed";
    return result;
}

}  // namespace rail50159
