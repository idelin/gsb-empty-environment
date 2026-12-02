// Embeddable LMP verification controller facade.
//
// One entry point per received datagram:
//   parse wire -> verify Class-250 HMAC -> match CC/NODE binding ->
//   monotonic MESSAGE_ID guard -> control-channel / verify state machine ->
//   encode and sign the appropriate Ack response.
//
// All security-critical state changes happen only after every check passes;
// rejected datagrams never mutate channel or verification state.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "lmp/auth.hpp"
#include "lmp/control_channel.hpp"
#include "lmp/verify.hpp"
#include "lmp/wire.hpp"

namespace lmp {

enum class RejectReason : uint8_t {
    None = 0,
    MalformedPacket,
    BadVersion,
    BadLength,
    UnknownMessageType,
    MissingAuth,
    UnknownAuthKey,
    HmacMismatch,
    IdentityMissing,
    ChannelNotFound,
    CcIdEchoMismatch,
    MessageIdInvalid,
    MessageIdReplay,
    ConfigNotNegotiated,
    HelloObjectMissing,
    HelloZeroSeq,
    HelloSeqRejected,
    BeginVerifyMissingObjects,
    TeLinkNotRegistered,
    VerifyPeerMismatch,
    VerifyTeMismatch,
    VerifyIdUnknown,
    VerifyWindowInactive,
    TooManyDataLinks,
    UnauthorizedInterface,
    UnverifiedDataLink,
    VerifyParameterRejected,
    UnknownMessageForController,
};

const char* rejectReasonString(RejectReason reason);

struct ProcessOutcome {
    bool accepted = false;
    RejectReason reason = RejectReason::None;
    std::string detail;
    uint16_t msg_type = 0;

    // Encoded, signed reply (ConfigAck/BeginVerifyAck/TestStatusSuccess/
    // LinkSummaryAck/EndVerifyAck). Empty for Hello and for silently dropped
    // (unauthenticated) datagrams.
    std::vector<uint8_t> response;

    // Convenience highlights of the processed request.
    uint32_t message_id = 0;
    uint32_t verify_id = 0;
    CcState channel_state = CcState::Init;
};

class LmpController {
public:
    LmpController();

    void setLocalNodeId(uint32_t node_id) { local_node_id_ = node_id; }
    uint32_t localNodeId() const { return local_node_id_; }

    AuthKeyStore& keys() { return keys_; }
    const AuthKeyStore& keys() const { return keys_; }

    ControlChannelRegistry& channels() { return channels_; }
    const ControlChannelRegistry& channels() const { return channels_; }

    VerifyManager& verify() { return verify_; }
    const VerifyManager& verify() const { return verify_; }

    void addChannelBinding(ChannelBinding binding);
    void registerTeLink(TeLinkRegistration registration);

    // Process one LMP datagram at logical time `now_ms` (test clocks are
    // injected; no wall-clock calls are made).
    ProcessOutcome process(const uint8_t* datagram, std::size_t length,
                          uint64_t now_ms);
    ProcessOutcome process(const std::vector<uint8_t>& datagram,
                          uint64_t now_ms);

    // Run the Hello dead-interval sweep over all channels and verify windows.
    void tick(uint64_t now_ms);

private:
    ProcessOutcome dispatch(const wire::ParsedMessage& message,
                           const uint8_t* raw, std::size_t raw_len,
                           uint64_t now_ms);

    std::vector<uint8_t> buildSignedAck(
        const ControlChannel& channel, uint32_t sign_key_id,
        wire::MsgType ack_type, uint8_t flags,
        const std::function<void(wire::MessageBuilder&)>& fill);

    uint32_t local_node_id_ = 1;
    AuthKeyStore keys_;
    ControlChannelRegistry channels_;
    VerifyManager verify_;
};

} // namespace lmp
