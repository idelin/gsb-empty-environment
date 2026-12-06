#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "simcrypt/cp_window.hpp"
#include "simcrypt/protocol.hpp"
#include "simcrypt/secure_buffer.hpp"

namespace simcrypt {

enum class Decision {
    Accepted,
    Rejected
};

// Machine-readable rejection reasons used by the session layer for logging
// and for driving transport-level error handling.
enum class RejectReason {
    None = 0,

    // Framing / canonical TLV errors.
    TruncatedFrame,
    BadVersion,
    BadLengthField,
    FrameLengthMismatch,
    TlvTruncated,
    TlvLengthOverflow,
    TlvAccumulationMismatch,

    // Authentication errors.
    AuthMissing,
    AuthMultiple,
    AuthBadLength,
    AuthMismatch,

    // Message / parameter policy.
    UnknownMessageType,
    MissingChannelId,
    MissingStreamId,
    MissingCpNumber,
    MissingAccessCriteria,
    MissingCwPerMsg,
    MissingCwCarrier,
    MissingEcmDatagram,
    DuplicateChannelId,
    DuplicateStreamId,
    DuplicateCpNumber,
    DuplicateAccessCriteria,
    DuplicateCwPerMsg,
    InvalidParameterLength,

    // Lifecycle state machine.
    ChannelNotFound,
    ChannelClosed,
    ChannelAlreadyExists,
    StreamNotFound,
    StreamClosed,
    StreamAlreadyExists,

    // CP anti-replay window.
    CpDuplicate,
    CpStale,
    CpJumpOutOfWindow,

    // CW content / count policy.
    CwCountMismatch,
    CwEmpty,
    CwLengthMismatch,
    CwCpSequenceMismatch
};

const char* rejectReasonName(RejectReason reason) noexcept;

struct GatewayConfig {
    // Shared HMAC-SHA256 key for the extension authentication TLV.
    Bytes hmac_key;
    AuthMode auth_mode = AuthMode::Required;

    // CP_number modular replay window (1..64).
    unsigned cp_window = 32;

    // Reject message types outside the supported SimulCrypt set.
    bool strict_message_types = true;

    // CW_provision must carry an explicit CW_per_msg u8 TLV. When false, the
    // value negotiated in stream_setup is used as the expected carrier count.
    bool require_cw_per_msg_in_provision = true;

    // Require the CP_CW_combination CP sequence to start at CP_number and
    // increment by one per carrier (current + next crypto periods).
    bool enforce_contiguous_cw_cps = true;

    // When non-zero, every CW must have exactly this many bytes (e.g. 8 for
    // DVB-CSA or 16 for CSA3/AES). Zero accepts any non-empty CW.
    std::uint16_t expected_cw_length = 0;

    // Require access_criteria to be present exactly once in CW_provision.
    bool require_access_criteria = true;
};

// One validated CW delivery. The buffer is shared with the gateway's retained
// store; channel/stream close wipes the underlying bytes even if the session
// layer still holds this lease.
struct CwDelivery {
    std::uint16_t cp = 0;
    std::shared_ptr<SecureBuffer> cw;
};

struct GatewayResult {
    Decision decision = Decision::Rejected;
    RejectReason reason = RejectReason::None;
    std::string detail;

    std::uint16_t message_type = 0;
    std::uint16_t channel_id = 0;
    std::uint16_t stream_id = 0;
    std::uint16_t cp_number = 0;

    // Validated CWs delivered by an accepted CW_provision.
    std::vector<CwDelivery> cw_deliveries;

    // Encrypted ECM payload delivered by an accepted ECM_response.
    Bytes ecm_datagram;

    // Outbound response frame (setup/test/status/close responses) that the
    // transport session layer should send back to the peer. Empty when the
    // message is a one-way control-word/ECM layer message or was rejected.
    Bytes response_frame;

    bool accepted() const noexcept { return decision == Decision::Accepted; }
};

namespace detail {

struct StreamContext {
    std::uint16_t stream_id = 0;
    CpReplayWindow cp_window;
    std::uint8_t negotiated_cw_per_msg = 0;
    std::map<std::uint16_t, std::shared_ptr<SecureBuffer>> cw_by_cp;

    explicit StreamContext(std::uint16_t id, unsigned window)
        : stream_id(id), cp_window(window) {}
};

struct ChannelContext {
    std::uint16_t channel_id = 0;
    std::uint16_t super_cas_id = 0;
    std::unordered_map<std::uint16_t, std::unique_ptr<StreamContext>> streams;
};

}  // namespace detail

// Stateful, fail-closed SimulCrypt authentication and lifecycle gate.
//
// A single instance represents one transport session (one TCP connection).
// It is not thread-safe; the transport session layer serializes calls.
class SecureGateway {
public:
    explicit SecureGateway(GatewayConfig config);

    // Convenience constructor for the common case.
    SecureGateway(const Bytes& hmac_key, unsigned cp_window = 32);

    // Feed one complete wire frame (exactly message_length bytes). The
    // transport layer may use probeFrameLength() to accumulate frames.
    GatewayResult process(const Bytes& frame);
    GatewayResult process(const std::uint8_t* frame, std::size_t length);

    // Local/session-initiated teardown (e.g. transport disconnect). Performs
    // the same cascade destruction and CW zeroing as a received close.
    void closeChannel(std::uint16_t channel_id);
    void closeStream(std::uint16_t channel_id, std::uint16_t stream_id);
    void reset();

    const GatewayConfig& config() const noexcept { return config_; }

    // Introspection / audit helpers (also used by unit tests).
    bool hasChannel(std::uint16_t channel_id) const;
    bool hasStream(std::uint16_t channel_id, std::uint16_t stream_id) const;
    std::size_t channelCount() const;
    std::size_t streamCount(std::uint16_t channel_id) const;
    std::size_t retainedCwBytes() const;
    bool lastAcceptedCp(std::uint16_t channel_id, std::uint16_t stream_id,
                        std::uint16_t& cp) const;

private:
    GatewayResult reject(RejectReason reason, std::string detail,
                         std::uint16_t message_type) const;
    GatewayResult accept(GatewayResult& result) const;

    GatewayResult handleChannelSetup(const ParsedMessage& message,
                                      GatewayResult& result);
    GatewayResult handleChannelTest(const ParsedMessage& message,
                                    GatewayResult& result);
    GatewayResult handleChannelStatus(const ParsedMessage& message,
                                       GatewayResult& result);
    GatewayResult handleChannelClose(const ParsedMessage& message,
                                      GatewayResult& result);
    GatewayResult handleStreamSetup(const ParsedMessage& message,
                                    GatewayResult& result);
    GatewayResult handleStreamStatus(const ParsedMessage& message,
                                      GatewayResult& result);
    GatewayResult handleStreamClose(const ParsedMessage& message,
                                     GatewayResult& result);
    GatewayResult handleCwProvision(const ParsedMessage& message,
                                     GatewayResult& result);
    GatewayResult handleEcmResponse(const ParsedMessage& message,
                                     GatewayResult& result);

    Bytes buildChannelResponse(std::uint16_t message_type,
                               std::uint16_t channel_id,
                               std::uint16_t status) const;
    Bytes buildStreamResponse(std::uint16_t message_type,
                               std::uint16_t channel_id,
                               std::uint16_t stream_id,
                               std::uint16_t status) const;

    void cascadeCloseChannel(detail::ChannelContext& channel);
    void wipeStreamCws(detail::StreamContext& stream);
    static std::uint32_t streamTombstoneKey(std::uint16_t channel_id,
                                            std::uint16_t stream_id) noexcept;

    GatewayConfig config_;
    std::unordered_map<std::uint16_t, std::unique_ptr<detail::ChannelContext>>
        channels_;
    // Tombstones distinguish "never existed / unknown" from "explicitly
    // closed" so the gate can report ChannelClosed / StreamClosed precisely.
    std::unordered_set<std::uint16_t> closed_channels_;
    std::unordered_set<std::uint32_t> closed_streams_;
};

}  // namespace simcrypt
