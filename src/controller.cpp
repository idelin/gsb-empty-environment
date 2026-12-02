#include "lmp/controller.hpp"

#include <utility>

namespace lmp {

const char* rejectReasonString(RejectReason reason) {
    switch (reason) {
    case RejectReason::None: return "accepted";
    case RejectReason::MalformedPacket: return "malformed packet";
    case RejectReason::BadVersion: return "bad LMP version";
    case RejectReason::BadLength: return "bad LMP length";
    case RejectReason::UnknownMessageType: return "unknown message type";
    case RejectReason::MissingAuth: return "missing integrity AUTH object";
    case RejectReason::UnknownAuthKey: return "unknown AUTH Key ID";
    case RejectReason::HmacMismatch: return "HMAC-SHA256 verification failed";
    case RejectReason::IdentityMissing: return "missing CC_ID/NODE_ID identity";
    case RejectReason::ChannelNotFound: return "no bound control channel for identity";
    case RejectReason::CcIdEchoMismatch: return "echoed remote CC_ID mismatch";
    case RejectReason::MessageIdInvalid: return "invalid MESSAGE_ID";
    case RejectReason::MessageIdReplay: return "MESSAGE_ID replay or rollback";
    case RejectReason::ConfigNotNegotiated: return "Config negotiation not completed";
    case RejectReason::HelloObjectMissing: return "Hello object missing";
    case RejectReason::HelloZeroSeq: return "Hello TxSeqNum is zero";
    case RejectReason::HelloSeqRejected: return "Hello sequence outside ring window";
    case RejectReason::BeginVerifyMissingObjects: return "BeginVerify missing TE_LINK/BEGIN_VERIFY";
    case RejectReason::TeLinkNotRegistered: return "TE link not registered";
    case RejectReason::VerifyPeerMismatch: return "Verify_ID peer NODE_ID mismatch";
    case RejectReason::VerifyTeMismatch: return "Verify_ID cross-TE link use";
    case RejectReason::VerifyIdUnknown: return "unknown or missing Verify_ID";
    case RejectReason::VerifyWindowInactive: return "Verify window inactive/expired";
    case RejectReason::TooManyDataLinks: return "data link count exceeds cap";
    case RejectReason::UnauthorizedInterface: return "unauthorized interface id";
    case RejectReason::UnverifiedDataLink: return "DATA_LINK not verified this round";
    case RejectReason::VerifyParameterRejected: return "BeginVerify parameters rejected";
    case RejectReason::UnknownMessageForController: return "message type not handled";
    }
    return "unknown rejection";
}

namespace {

RejectReason mapParseError(wire::ParseError error) {
    switch (error) {
    case wire::ParseError::BadVersion:
        return RejectReason::BadVersion;
    case wire::ParseError::UnknownMessageType:
        return RejectReason::UnknownMessageType;
    case wire::ParseError::LengthTooSmall:
    case wire::ParseError::LengthMisaligned:
    case wire::ParseError::LengthOutOfBounds:
        return RejectReason::BadLength;
    case wire::ParseError::None:
        return RejectReason::None;
    case wire::ParseError::TruncatedHeader:
    case wire::ParseError::TruncatedObjectHeader:
    case wire::ParseError::BadObjectLength:
    case wire::ParseError::ObjectOverflow:
    case wire::ParseError::BadObjectBody:
    case wire::ParseError::MissingAuthObject:
        return RejectReason::MalformedPacket;
    }
    return RejectReason::MalformedPacket;
}

RejectReason mapVerifyError(VerifyError error) {
    switch (error) {
    case VerifyError::None: return RejectReason::None;
    case VerifyError::TeLinkNotRegistered:
        return RejectReason::TeLinkNotRegistered;
    case VerifyError::PeerMismatch:
        return RejectReason::VerifyPeerMismatch;
    case VerifyError::TeLinkMismatch:
        return RejectReason::VerifyTeMismatch;
    case VerifyError::VerifyIdNotFound:
        return RejectReason::VerifyIdUnknown;
    case VerifyError::VerifyWindowInactive:
        return RejectReason::VerifyWindowInactive;
    case VerifyError::TooManyDataLinks:
    case VerifyError::SummaryCountExceeded:
        return RejectReason::TooManyDataLinks;
    case VerifyError::UnauthorizedInterface:
        return RejectReason::UnauthorizedInterface;
    case VerifyError::UnverifiedDataLink:
        return RejectReason::UnverifiedDataLink;
    case VerifyError::CapacityExceeded:
    case VerifyError::BadBeginVerifyParameters:
    case VerifyError::WindowAlreadyActive:
        return RejectReason::VerifyParameterRejected;
    }
    return RejectReason::MalformedPacket;
}

uint32_t primaryInterface(const wire::ParsedMessage& message) {
    if (!message.data_links.empty()) {
        const wire::DataLinkInfo& link = message.data_links.front();
        if (link.local_interface != 0U) {
            return link.local_interface;
        }
        return link.remote_interface;
    }
    if (!message.interface_ids.empty()) {
        return message.interface_ids.front();
    }
    return 0;
}

std::vector<uint32_t> claimedInterfaces(const wire::ParsedMessage& message) {
    std::vector<uint32_t> ids;
    if (!message.data_links.empty()) {
        for (const wire::DataLinkInfo& link : message.data_links) {
            ids.push_back(link.local_interface != 0U ? link.local_interface
                                                      : link.remote_interface);
        }
    } else {
        ids = message.interface_ids;
    }
    return ids;
}

} // namespace

LmpController::LmpController() = default;

void LmpController::addChannelBinding(ChannelBinding binding) {
    channels_.add(std::move(binding));
}

void LmpController::registerTeLink(TeLinkRegistration registration) {
    verify_.registerTeLink(std::move(registration));
}

ProcessOutcome LmpController::process(const uint8_t* datagram,
                                     std::size_t length, uint64_t now_ms) {
    ProcessOutcome outcome;
    if (datagram == nullptr || length < wire::kCommonHeaderSize) {
        outcome.reason = RejectReason::MalformedPacket;
        outcome.detail = "datagram shorter than 12-byte LMP header";
        return outcome;
    }
    outcome.msg_type = wire::beGet16(datagram + 2);

    wire::ParsedMessage message;
    const wire::ParseError parse_error =
        wire::parseMessage(datagram, length, message);
    if (parse_error != wire::ParseError::None) {
        outcome.reason = mapParseError(parse_error);
        outcome.detail = wire::parseErrorString(parse_error);
        return outcome;
    }
    outcome.msg_type = message.header.msg_type;

    // 1) Integrity first: no state machine is reachable without a valid MAC.
    if (!message.auth.present) {
        outcome.reason = RejectReason::MissingAuth;
        outcome.detail = "Class-250 AUTH object absent";
        return outcome;
    }
    if (!keys_.hasKey(message.auth.key_id)) {
        outcome.reason = RejectReason::UnknownAuthKey;
        outcome.detail = "Key ID " + std::to_string(message.auth.key_id) +
                         " is not provisioned";
        return outcome;
    }
    if (!keys_.verify(datagram, length, message)) {
        outcome.reason = RejectReason::HmacMismatch;
        outcome.detail = "HMAC-SHA256 over canonical message mismatch";
        return outcome;
    }

    // 2) Strict binding tuple match: sender CC_ID + authorized NODE_ID and
    //    the echoed local CC_ID must all agree.
    if (!message.cc_id.has_local || !message.node_id.present ||
        message.node_id.ipv6) {
        outcome.reason = RejectReason::IdentityMissing;
        outcome.detail = "CC_ID (C-Type Local) and u32 NODE_ID required";
        return outcome;
    }
    ControlChannel* channel =
        channels_.findByIdentity(message.cc_id.local, message.node_id.ipv4);
    if (channel == nullptr) {
        outcome.reason = RejectReason::ChannelNotFound;
        outcome.detail = "no bound channel for CC_ID=" +
                         std::to_string(message.cc_id.local) + " NODE_ID=" +
                         std::to_string(message.node_id.ipv4);
        return outcome;
    }
    const ChannelBinding& binding = channel->binding();
    if (message.cc_id.has_remote &&
        message.cc_id.remote != binding.local_cc_id) {
        outcome.reason = RejectReason::CcIdEchoMismatch;
        outcome.detail = "echoed CC_ID " + std::to_string(message.cc_id.remote) +
                         " != local CC_ID " +
                         std::to_string(binding.local_cc_id);
        return outcome;
    }
    outcome.channel_state = channel->state();

    return dispatch(message, datagram, length, now_ms);
}

ProcessOutcome LmpController::process(const std::vector<uint8_t>& datagram,
                                     uint64_t now_ms) {
    return process(datagram.data(), datagram.size(), now_ms);
}

void LmpController::tick(uint64_t now_ms) {
    for (ControlChannel& channel : channels_.channels()) {
        channel.evaluateLiveness(now_ms);
    }
    verify_.expireWindows(now_ms);
}

std::vector<uint8_t> LmpController::buildSignedAck(
    const ControlChannel& channel, uint32_t sign_key_id,
    wire::MsgType ack_type, uint8_t flags,
    const std::function<void(wire::MessageBuilder&)>& fill) {
    wire::MessageBuilder builder(static_cast<uint16_t>(ack_type), flags);
    builder.addCcId(channel.binding().local_cc_id,
                    channel.binding().remote_cc_id);
    builder.addNodeId(local_node_id_);
    if (fill) {
        fill(builder);
    }
    builder.addAuthPlaceholder(sign_key_id);
    std::vector<uint8_t> packet = builder.build();
    keys_.sign(packet, sign_key_id);
    return packet;
}

namespace {

ProcessOutcome reject(RejectReason reason, std::string detail) {
    ProcessOutcome outcome;
    outcome.reason = reason;
    outcome.detail = std::move(detail);
    return outcome;
}

} // namespace

ProcessOutcome LmpController::dispatch(const wire::ParsedMessage& message,
                                    const uint8_t* raw, std::size_t raw_len,
                                    uint64_t now_ms) {
    (void)raw;
    (void)raw_len;

    ProcessOutcome outcome;
    outcome.msg_type = message.header.msg_type;

    ControlChannel* channel = channels_.findByIdentity(message.cc_id.local,
                                                   message.node_id.ipv4);
    if (channel == nullptr) {
        return reject(RejectReason::ChannelNotFound,
                      "channel vanished during dispatch");
    }
    const ChannelBinding& binding = channel->binding();

    // Every request other than Config requires a completed Config exchange on
    // this bound channel (RFC 4204 control-channel activation ordering).
    if (message.header.msg_type != static_cast<uint16_t>(wire::MsgType::Config) &&
        channel->state() == CcState::Init) {
        return reject(RejectReason::ConfigNotNegotiated,
                      "channel has not completed Config negotiation");
    }

    switch (static_cast<wire::MsgType>(message.header.msg_type)) {
    case wire::MsgType::Config: {
        if (!message.message_id.present || message.message_id.id == 0U) {
            return reject(RejectReason::MessageIdInvalid,
                          "Config requires a non-zero MESSAGE_ID");
        }
        if (!channel->acceptMessageId(message.message_id.id)) {
            outcome.reason = RejectReason::MessageIdReplay;
            outcome.detail = "Config MESSAGE_ID " +
                             std::to_string(message.message_id.id) +
                             " is not greater than " +
                             std::to_string(channel->lastMessageId());
            outcome.msg_type = message.header.msg_type;
            outcome.channel_state = channel->state();
            return outcome;
        }
        channel->applyConfig(message.config_present ? message.config
                                                     : wire::ConfigParameters{},
                             now_ms);

        outcome.accepted = true;
        outcome.message_id = message.message_id.id;
        outcome.channel_state = channel->state();
        outcome.response = buildSignedAck(
            *channel, message.auth.key_id, wire::MsgType::ConfigAck, 0,
            [&](wire::MessageBuilder& ack) {
                ack.addMessageIdAck(message.message_id.id);
            });
        return outcome;
    }

    case wire::MsgType::Hello: {
        if (!message.hello.present) {
            return reject(RejectReason::HelloObjectMissing,
                          "Hello message lacks HELLO object");
        }
        if (channel->state() == CcState::Init) {
            return reject(RejectReason::ConfigNotNegotiated,
                          "Hello received before completed Config exchange");
        }
        const HelloResult hello = channel->onHello(message, now_ms);
        outcome.channel_state = hello.state;
        if (!hello.accepted) {
            outcome.reason = (hello.verdict == HelloVerdict::ZeroTxSeq)
                                 ? RejectReason::HelloZeroSeq
                                 : RejectReason::HelloSeqRejected;
            outcome.detail = helloVerdictString(hello.verdict);
            return outcome;
        }
        outcome.accepted = true;
        outcome.channel_state = hello.state;
        return outcome;
    }

    case wire::MsgType::BeginVerify: {
        if (!message.begin_verify.present || !message.te_link.present ||
            message.te_link.linkId() == 0U) {
            return reject(RejectReason::BeginVerifyMissingObjects,
                          "BeginVerify requires BEGIN_VERIFY and TE_LINK");
        }
        const uint32_t te_link_id = message.te_link.linkId();
        const OpenWindowResult opened = verify_.openWindow(
            te_link_id, binding.authorized_node_id,
            message.begin_verify.verify_interval_ms,
            message.begin_verify.number_of_data_links, now_ms);
        outcome.verify_id = opened.verify_id;
        if (!opened.ok) {
            outcome.reason = mapVerifyError(opened.error);
            outcome.detail = verifyErrorString(opened.error);
            outcome.channel_state = channel->state();
            return outcome;
        }
        outcome.accepted = true;
        outcome.channel_state = channel->state();
        outcome.response = buildSignedAck(
            *channel, message.auth.key_id, wire::MsgType::BeginVerifyAck, 0,
            [&](wire::MessageBuilder& ack) {
                ack.addVerifyId(opened.verify_id);
                ack.addTeLink(message.te_link.local_id,
                              message.te_link.remote_id,
                              message.te_link.ctype);
            });
        return outcome;
    }

    case wire::MsgType::Test: {
        if (!message.verify_id.present) {
            return reject(RejectReason::VerifyIdUnknown,
                          "Test requires VERIFY_ID");
        }
        const uint32_t interface_id = primaryInterface(message);
        if (interface_id == 0U) {
            return reject(RejectReason::MalformedPacket,
                          "Test requires a DATA_LINK/INTERFACE_ID identity");
        }
        const bool has_te = message.te_link.present;
        const uint32_t claimed_te = has_te ? message.te_link.linkId() : 0U;
        const TestAcceptance test = verify_.acceptTest(
            message.verify_id.id, binding.authorized_node_id, claimed_te,
            has_te, interface_id, now_ms);
        outcome.verify_id = message.verify_id.id;
        outcome.channel_state = channel->state();
        if (!test.accepted) {
            outcome.reason = mapVerifyError(test.error);
            outcome.detail = verifyErrorString(test.error);
            return outcome;
        }
        outcome.accepted = true;
        outcome.response = buildSignedAck(
            *channel, message.auth.key_id,
            wire::MsgType::TestStatusSuccess, 0,
            [&](wire::MessageBuilder& ack) {
                ack.addVerifyId(message.verify_id.id);
                ack.addDataLink(interface_id, 0);
            });
        return outcome;
    }

    case wire::MsgType::LinkSummary: {
        if (!message.message_id.present || message.message_id.id == 0U) {
            return reject(RejectReason::MessageIdInvalid,
                          "LinkSummary requires a non-zero MESSAGE_ID");
        }
        if (!channel->acceptMessageId(message.message_id.id)) {
            outcome.reason = RejectReason::MessageIdReplay;
            outcome.detail = "LinkSummary MESSAGE_ID " +
                             std::to_string(message.message_id.id) +
                             " is not greater than " +
                             std::to_string(channel->lastMessageId());
            outcome.channel_state = channel->state();
            return outcome;
        }
        if (!message.verify_id.present || !message.te_link.present) {
            return reject(RejectReason::VerifyIdUnknown,
                          "LinkSummary must bind VERIFY_ID and TE_LINK for "
                          "this verification round");
        }
        const std::vector<uint32_t> claimed = claimedInterfaces(message);
        const SummaryCheckResult summary = verify_.checkLinkSummary(
            message.verify_id.id, binding.authorized_node_id,
            message.te_link.linkId(), claimed, now_ms);
        outcome.verify_id = message.verify_id.id;
        outcome.message_id = message.message_id.id;
        outcome.channel_state = channel->state();
        if (!summary.accepted) {
            outcome.reason = mapVerifyError(summary.error);
            outcome.detail = verifyErrorString(summary.error);
            if (!summary.missing_interfaces.empty()) {
                outcome.detail += "; missing: ";
                for (std::size_t i = 0; i < summary.missing_interfaces.size();
                     ++i) {
                    if (i != 0U) {
                        outcome.detail += ",";
                    }
                    outcome.detail +=
                        std::to_string(summary.missing_interfaces[i]);
                }
            }
            return outcome;
        }
        outcome.accepted = true;
        outcome.response = buildSignedAck(
            *channel, message.auth.key_id, wire::MsgType::LinkSummaryAck, 0,
            [&](wire::MessageBuilder& ack) {
                ack.addMessageIdAck(message.message_id.id);
                ack.addVerifyId(message.verify_id.id);
            });
        return outcome;
    }

    case wire::MsgType::EndVerify: {
        if (!message.verify_id.present) {
            return reject(RejectReason::VerifyIdUnknown,
                          "EndVerify requires VERIFY_ID");
        }
        const VerifyWindow* window = verify_.findWindow(message.verify_id.id);
        if (window == nullptr) {
            return reject(RejectReason::VerifyIdUnknown,
                           "unknown VERIFY_ID " +
                               std::to_string(message.verify_id.id));
        }
        if (window->peer_node_id != binding.authorized_node_id) {
            return reject(RejectReason::VerifyPeerMismatch,
                          "EndVerify VERIFY_ID belongs to another peer");
        }
        verify_.closeWindow(message.verify_id.id);
        outcome.accepted = true;
        outcome.verify_id = message.verify_id.id;
        outcome.channel_state = channel->state();
        outcome.response = buildSignedAck(
            *channel, message.auth.key_id, wire::MsgType::EndVerifyAck, 0,
            [&](wire::MessageBuilder& ack) {
                ack.addVerifyId(message.verify_id.id);
            });
        return outcome;
    }

    case wire::MsgType::ConfigAck:
    case wire::MsgType::ConfigNack:
    case wire::MsgType::BeginVerifyAck:
    case wire::MsgType::BeginVerifyNack:
    case wire::MsgType::EndVerifyAck:
    case wire::MsgType::TestStatusSuccess:
    case wire::MsgType::TestStatusFailure:
    case wire::MsgType::LinkSummaryAck:
    case wire::MsgType::LinkSummaryNack:
        outcome.reason = RejectReason::UnknownMessageForController;
        outcome.detail = "controller processes request messages only";
        return outcome;
    }
}

} // namespace lmp
