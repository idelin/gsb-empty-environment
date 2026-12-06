#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

#include "rail50159/common.hpp"
#include "rail50159/frame.hpp"
#include "rail50159/frame_codec.hpp"
#include "rail50159/sequence_window.hpp"
#include "rail50159/time.hpp"

namespace rail50159 {

enum class ChannelRole : std::uint8_t {
    Initiator,
    Responder
};

enum class ChannelState : std::uint8_t {
    Idle,
    Handshaking,
    Connected,
    Closing,
    Closed
};

struct ChannelConfig {
    ChannelRole role = ChannelRole::Initiator;
    std::uint32_t local_etcs_id = 1001U;
    std::uint32_t peer_etcs_id = 1002U;
    Bytes pre_shared_key;

    // If absent, the initiator generates a random 32-bit connection instance.
    // The responder adopts the instance proposed by the authenticated Hello.
    std::optional<std::uint32_t> connection_instance;

    // Maximum accepted frame age and echoed round-trip time, in microseconds.
    std::uint64_t t_max_us = 5'000'000U;
    std::uint64_t clock_skew_us = 100'000U;

    std::size_t receive_window_size = 64U;
    std::uint64_t initial_sequence = 0;
    std::size_t minimum_key_bytes = 16U;

    std::shared_ptr<Clock> clock;
    std::shared_ptr<NonceSource> nonce_source;
};

struct ReceiveResult {
    ErrorCode code = ErrorCode::Ok;
    std::string detail;
    ChannelState state = ChannelState::Idle;
    FrameType frame_type = FrameType::Data;
    Bytes payload;
    Bytes reply;
    bool has_reply = false;
    bool data_accepted = false;
    std::uint32_t accepted_sequence = 0;
    std::uint32_t acknowledged_sequence = 0;
    std::uint64_t round_trip_us = 0;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
};

class SecureChannel {
public:
    explicit SecureChannel(ChannelConfig config);

    const ChannelConfig& config() const noexcept;
    ChannelState state() const noexcept;
    std::uint32_t connectionInstance() const;
    std::uint32_t localEtcsId() const noexcept;
    std::uint32_t peerEtcsId() const noexcept;
    std::uint32_t nextDataSequence() const noexcept;
    const SequenceWindow& receiveWindow() const noexcept;

    // Builds outgoing datagrams. These methods require the corresponding state.
    Bytes startHandshake();
    Bytes sendData(const Bytes& payload);
    Bytes sendData(const std::string& payload);
    Bytes requestClose();

    // Validates one inbound datagram and updates the channel state machine.
    // A non-empty result.reply must be transmitted back to the peer when set.
    ReceiveResult receive(const Bytes& wire);

    // Exposed for diagnostics and deterministic host integrations.
    std::uint64_t nowMicroseconds() const;

private:
    ReceiveResult reject(ErrorCode code, std::string detail, FrameType type) const;
    ReceiveResult accept(FrameType type) const;

    std::uint64_t nextNonce();
    std::uint32_t nextConnectionInstance();
    std::uint64_t issueTimestamp();
    Bytes sealFrame(FrameType type, std::uint32_t sequence, const Bytes& payload,
                    std::uint64_t nonce);

    ErrorCode validateDirection(const SecurityHeader& header) const;
    TimingDecision validateTiming(const SecurityHeader& header) const;
    void rememberPeerTimestamp(std::uint64_t timestamp);
    void recordSentTimestamp(std::uint64_t timestamp, std::uint32_t sequence);
    void pruneSentTimestamps(std::uint64_t now_us);

    ReceiveResult handleHello(const DecodedFrame& frame);
    ReceiveResult handleHelloAck(const DecodedFrame& frame);
    ReceiveResult handleConfirm(const DecodedFrame& frame);
    ReceiveResult handleData(const DecodedFrame& frame);
    ReceiveResult handleAck(const DecodedFrame& frame);
    ReceiveResult handleCloseRequest(const DecodedFrame& frame);
    ReceiveResult handleCloseAck(const DecodedFrame& frame);

    ChannelConfig config_;
    FrameCodec codec_;
    SequenceWindow receive_window_;
    TimingGuard timing_;

    ChannelState state_ = ChannelState::Idle;
    std::optional<std::uint32_t> connection_instance_;
    std::uint32_t tx_sequence_ = 0;

    std::uint64_t last_peer_timestamp_ = 0;
    bool has_peer_timestamp_ = false;
    std::uint64_t last_issued_timestamp_ = 0;
    bool has_issued_timestamp_ = false;
    std::unordered_map<std::uint64_t, std::uint32_t> sent_timestamps_;

    std::uint64_t pending_client_nonce_ = 0;
    std::uint64_t pending_server_nonce_ = 0;
    std::uint64_t close_nonce_ = 0;
    Bytes last_hello_reply_;
};

}  // namespace rail50159
