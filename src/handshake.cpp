#include "shim6/handshake.hpp"

#include <utility>

namespace shim6 {

namespace {

Option makeUlidOption(const UlidPair& pair) {
    return Option{static_cast<std::uint8_t>(OptionType::UlidPair), encodeUlidPairData(pair)};
}

Option makeLocatorOption(const LocatorListOption& list) {
    return Option{static_cast<std::uint8_t>(OptionType::LocatorList),
                  encodeLocatorListData(list)};
}

Option makeValidatorOption(const ValidatorToken& token) {
    return Option{static_cast<std::uint8_t>(OptionType::ResponderValidator), token.encode()};
}

Result<ShimMessage> decodeControl(const PacketEnvelope& packet, MessageType expected) {
    Result<ShimMessage> decoded = decodeMessage(packet.shim);
    if (!decoded.ok()) {
        return Result<ShimMessage>(decoded.error(), decoded.message());
    }
    ShimMessage message = decoded.take();
    if (message.type != expected) {
        return Result<ShimMessage>(ProtocolError::StateViolation, "unexpected SHIM6 message type");
    }
    return message;
}

} // namespace

HandshakeInitiator::HandshakeInitiator(RandomSource& random, Clock& clock,
                                       LocatorOwnershipCallback ownership)
    : random_(random), clock_(clock), ownership_(std::move(ownership)) {}

std::uint64_t HandshakeInitiator::allocateTag() {
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::uint64_t tag = (static_cast<std::uint64_t>(random_.nextU32()) << 15) |
                            static_cast<std::uint64_t>(random_.nextU32() & 0x7fffU);
        if (isValidContextTag(tag)) {
            return tag;
        }
    }
    return 0;
}

std::uint32_t HandshakeInitiator::allocateNonce() {
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::uint32_t nonce = random_.nextU32();
        if (nonce != 0) {
            return nonce;
        }
    }
    return 1;
}

Result<HandshakePacket> HandshakeInitiator::createI1(const Ipv6Address& local_ulid,
                                                    const Ipv6Address& peer_ulid,
                                                    const LocatorListOption& local_locators) {
    if (local_ulid.isUnspecified() || peer_ulid.isUnspecified()) {
        return Result<HandshakePacket>(ProtocolError::InvalidAddress, "invalid ULID pair");
    }
    std::uint64_t tag = allocateTag();
    std::uint32_t nonce = allocateNonce();
    if (tag == 0 || nonce == 0) {
        return Result<HandshakePacket>(ProtocolError::RandomFailure, "random source failed");
    }

    UlidPair pair{local_ulid, peer_ulid};
    PendingSession pending;
    pending.local_ulid = local_ulid;
    pending.peer_ulid = peer_ulid;
    pending.local_tag = tag;
    pending.initiator_nonce = nonce;
    pending.local_locators = local_locators;

    ShimMessage message;
    message.type = MessageType::I1;
    message.context_tag = tag;
    message.initiator_nonce = nonce;
    message.options.push_back(makeUlidOption(pair));
    if (!local_locators.locators.empty()) {
        message.options.push_back(makeLocatorOption(local_locators));
    }

    Result<Bytes> encoded = encodeMessage(message);
    if (!encoded.ok()) {
        return Result<HandshakePacket>(encoded.error(), encoded.message());
    }

    Bytes wire = encoded.take();
    pending_.emplace(nonce, std::move(pending));

    HandshakePacket packet;
    packet.shim = wire;
    packet.envelope.source = local_ulid;
    packet.envelope.destination = peer_ulid;
    packet.envelope.shim = wire;
    return packet;
}

Result<HandshakeInitiator::PendingSession*> HandshakeInitiator::findPending(
    std::uint32_t initiator_nonce, const UlidPair& pair) {
    auto it = pending_.find(initiator_nonce);
    if (it == pending_.end()) {
        return Result<PendingSession*>(ProtocolError::ContextNotFound,
                                      "no pending Initiator session for nonce");
    }
    if (it->second.local_ulid != pair.initiator || it->second.peer_ulid != pair.responder) {
        return Result<PendingSession*>(ProtocolError::NonceMismatch,
                                      "ULID pair does not match pending session");
    }
    return &it->second;
}

Result<R1Acceptance> HandshakeInitiator::acceptR1(const PacketEnvelope& packet) {
    Result<ShimMessage> decoded = decodeControl(packet, MessageType::R1);
    if (!decoded.ok()) {
        return Result<R1Acceptance>(decoded.error(), decoded.message());
    }
    ShimMessage message = decoded.take();
    if (!message.has_ulid_pair) {
        return Result<R1Acceptance>(ProtocolError::MissingOption, "R1 lacks ULID Pair");
    }

    Result<PendingSession*> pending_result =
        findPending(message.initiator_nonce, message.ulid_pair);
    if (!pending_result.ok()) {
        return Result<R1Acceptance>(pending_result.error(), pending_result.message());
    }
    PendingSession* pending = pending_result.value();

    if (message.responder_nonce == 0 || !isValidContextTag(message.context_tag)) {
        return Result<R1Acceptance>(ProtocolError::BadContextTag, "invalid R1 tag or Responder Nonce");
    }

    const Option* validator_option = findOption(message, OptionType::ResponderValidator);
    if (validator_option == nullptr) {
        return Result<R1Acceptance>(ProtocolError::MissingOption, "R1 lacks Responder Validator");
    }
    Result<ValidatorToken> token_result = ValidatorToken::decode(validator_option->data);
    if (!token_result.ok()) {
        return Result<R1Acceptance>(token_result.error(), token_result.message());
    }
    ValidatorToken token = token_result.take();

    if (token.initiator_ulid != pending->local_ulid ||
        token.responder_ulid != pending->peer_ulid ||
        token.initiator_tag != pending->local_tag ||
        token.responder_tag != message.context_tag ||
        token.initiator_nonce != pending->initiator_nonce ||
        token.responder_nonce != message.responder_nonce) {
        return Result<R1Acceptance>(ProtocolError::ValidatorMismatch,
                                   "R1 Validator does not bind the active session");
    }

    if (!message.has_locator_list) {
        return Result<R1Acceptance>(ProtocolError::MissingOption, "R1 lacks Locator List");
    }
    Status ownership = ownership_(pending->peer_ulid, message.locator_list);
    if (!ownership.ok()) {
        return Result<R1Acceptance>(ownership.error(), ownership.message());
    }

    pending->responder_tag = message.context_tag;
    pending->responder_nonce = message.responder_nonce;
    pending->peer_locators = message.locator_list;
    pending->validator = token;
    pending->i2_sent = true;

    ShimMessage i2;
    i2.type = MessageType::I2;
    i2.context_tag = pending->local_tag;
    i2.initiator_nonce = pending->initiator_nonce;
    i2.responder_nonce = pending->responder_nonce;
    i2.options.push_back(makeUlidOption(UlidPair{pending->local_ulid, pending->peer_ulid}));
    if (!pending->local_locators.locators.empty()) {
        i2.options.push_back(makeLocatorOption(pending->local_locators));
    }
    i2.options.push_back(*validator_option);

    Result<Bytes> encoded = encodeMessage(i2);
    if (!encoded.ok()) {
        return Result<R1Acceptance>(encoded.error(), encoded.message());
    }

    R1Acceptance acceptance;
    acceptance.i2 = encoded.take();
    acceptance.validator = token;
    acceptance.envelope.source = pending->local_locators.locators.empty()
                                     ? pending->local_ulid
                                     : pending->local_locators.locators.front();
    acceptance.envelope.destination = message.locator_list.locators.empty()
                                          ? pending->peer_ulid
                                          : message.locator_list.locators.front();
    acceptance.envelope.shim = acceptance.i2;
    return acceptance;
}

Result<Context> HandshakeInitiator::acceptR2(const PacketEnvelope& packet) {
    Result<ShimMessage> decoded = decodeControl(packet, MessageType::R2);
    if (!decoded.ok()) {
        return Result<Context>(decoded.error(), decoded.message());
    }
    ShimMessage message = decoded.take();
    if (!message.has_ulid_pair) {
        return Result<Context>(ProtocolError::MissingOption, "R2 lacks ULID Pair");
    }

    Result<PendingSession*> pending_result =
        findPending(message.initiator_nonce, message.ulid_pair);
    if (!pending_result.ok()) {
        return Result<Context>(pending_result.error(), pending_result.message());
    }
    PendingSession* pending = pending_result.value();
    if (!pending->i2_sent) {
        return Result<Context>(ProtocolError::StateViolation, "R2 before I2 was sent");
    }
    if (message.context_tag != pending->responder_tag) {
        return Result<Context>(ProtocolError::ContextTagCollision,
                               "R2 Context Tag does not match R1 responder tag");
    }
    if (message.responder_nonce != 0 && message.responder_nonce != pending->responder_nonce) {
        return Result<Context>(ProtocolError::NonceMismatch, "R2 Responder Nonce mismatch");
    }
    if (!message.has_locator_list) {
        return Result<Context>(ProtocolError::MissingOption, "R2 lacks Locator List");
    }
    Status ownership = ownership_(pending->peer_ulid, message.locator_list);
    if (!ownership.ok()) {
        return Result<Context>(ownership.error(), ownership.message());
    }
    if (message.locator_list.generation < pending->peer_locators.generation) {
        return Result<Context>(ProtocolError::GenerationRollback,
                                "R2 Locator List generation moved backwards");
    }

    Context context;
    context.phase = ContextPhase::Established;
    context.local_ulid = pending->local_ulid;
    context.peer_ulid = pending->peer_ulid;
    context.local_tag = pending->local_tag;
    context.peer_tag = pending->responder_tag;
    context.initiator_nonce = pending->initiator_nonce;
    context.responder_nonce = pending->responder_nonce;
    context.local_locators = pending->local_locators;
    context.peer_locators = message.locator_list;
    context.established_at = clock_.nowSeconds();
    context.last_activity = context.established_at;

    pending_.erase(pending->initiator_nonce);
    return context;
}

HandshakeResponder::HandshakeResponder(ValidatorAuthority& authority, Clock& clock,
                                     LocatorOwnershipCallback ownership,
                                     LocalLocatorProvider local_locator_provider,
                                     RandomSource& random, std::size_t context_capacity)
    : authority_(authority),
      clock_(clock),
      ownership_(std::move(ownership)),
      local_locator_provider_(std::move(local_locator_provider)),
      random_(random),
      contexts_(context_capacity) {}

std::uint64_t HandshakeResponder::allocateResponderTag() {
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::uint64_t tag = (static_cast<std::uint64_t>(random_.nextU32()) << 15) |
                            static_cast<std::uint64_t>(random_.nextU32() & 0x7fffU);
        if (isValidContextTag(tag) && contexts_.findByLocalTag(tag) == nullptr) {
            return tag;
        }
    }
    return 0;
}

std::uint32_t HandshakeResponder::allocateNonce() {
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::uint32_t nonce = random_.nextU32();
        if (nonce != 0) return nonce;
    }
    return 1;
}

std::vector<Option> HandshakeResponder::buildHandshakeOptions(
    const UlidPair& pair, const LocatorListOption* local_locators,
    const ValidatorToken* validator) const {
    std::vector<Option> options;
    options.push_back(makeUlidOption(pair));
    if (local_locators != nullptr && !local_locators->locators.empty()) {
        options.push_back(makeLocatorOption(*local_locators));
    }
    if (validator != nullptr) {
        options.push_back(makeValidatorOption(*validator));
    }
    return options;
}

Result<HandshakePacket> HandshakeResponder::handleI1(const PacketEnvelope& packet) {
    Result<ShimMessage> decoded = decodeControl(packet, MessageType::I1);
    if (!decoded.ok()) {
        return Result<HandshakePacket>(decoded.error(), decoded.message());
    }
    ShimMessage message = decoded.take();
    if (!message.has_ulid_pair) {
        return Result<HandshakePacket>(ProtocolError::MissingOption, "I1 lacks ULID Pair");
    }
    if (message.has_locator_list) {
        Status ownership = ownership_(message.ulid_pair.initiator, message.locator_list);
        if (!ownership.ok()) {
            return Result<HandshakePacket>(ownership.error(), ownership.message());
        }
    }

    ++i1_count_;
    std::uint64_t responder_tag = allocateResponderTag();
    std::uint32_t responder_nonce = allocateNonce();
    if (responder_tag == 0 || responder_nonce == 0) {
        return Result<HandshakePacket>(ProtocolError::RandomFailure, "random source failed");
    }

    LocatorListOption local_locators = local_locator_provider_(message.ulid_pair.responder);
    ValidatorClaims claims;
    claims.initiator_ulid = message.ulid_pair.initiator;
    claims.responder_ulid = message.ulid_pair.responder;
    claims.initiator_tag = message.context_tag;
    claims.responder_tag = responder_tag;
    claims.initiator_nonce = message.initiator_nonce;
    claims.responder_nonce = responder_nonce;
    ValidatorToken validator = authority_.issue(claims);

    ShimMessage reply;
    reply.type = MessageType::R1;
    reply.context_tag = responder_tag;
    reply.initiator_nonce = message.initiator_nonce;
    reply.responder_nonce = responder_nonce;
    reply.options = buildHandshakeOptions(message.ulid_pair, &local_locators, &validator);

    Result<Bytes> encoded = encodeMessage(reply);
    if (!encoded.ok()) {
        return Result<HandshakePacket>(encoded.error(), encoded.message());
    }

    HandshakePacket response;
    response.shim = encoded.take();
    response.envelope.source = message.ulid_pair.responder;
    response.envelope.destination = message.ulid_pair.initiator;
    response.envelope.shim = response.shim;
    return response;
}

Result<I2Acceptance> HandshakeResponder::handleI2(const PacketEnvelope& packet) {
    Result<ShimMessage> decoded = decodeControl(packet, MessageType::I2);
    if (!decoded.ok()) {
        return Result<I2Acceptance>(decoded.error(), decoded.message());
    }
    ShimMessage message = decoded.take();
    if (!message.has_ulid_pair) {
        return Result<I2Acceptance>(ProtocolError::MissingOption, "I2 lacks ULID Pair");
    }
    if (!message.has_locator_list) {
        return Result<I2Acceptance>(ProtocolError::MissingOption, "I2 lacks Locator List");
    }

    const Option* validator_option = findOption(message, OptionType::ResponderValidator);
    if (validator_option == nullptr) {
        return Result<I2Acceptance>(ProtocolError::MissingOption, "I2 lacks Responder Validator");
    }
    Result<ValidatorToken> token_result = ValidatorToken::decode(validator_option->data);
    if (!token_result.ok()) {
        return Result<I2Acceptance>(token_result.error(), token_result.message());
    }
    ValidatorToken token = token_result.take();

    Status authentication = authority_.authenticate(token);
    if (!authentication.ok()) {
        return Result<I2Acceptance>(authentication.error(), authentication.message());
    }

    ValidatorClaims expected = token.claims();
    expected.initiator_ulid = message.ulid_pair.initiator;
    expected.responder_ulid = message.ulid_pair.responder;
    expected.initiator_tag = message.context_tag;
    expected.initiator_nonce = message.initiator_nonce;
    expected.responder_nonce = message.responder_nonce;
    if (!token.sameBinding(expected)) {
        return Result<I2Acceptance>(ProtocolError::ValidatorMismatch,
                                   "I2 fields do not match validated R1 binding");
    }

    Status ownership = ownership_(message.ulid_pair.initiator, message.locator_list);
    if (!ownership.ok()) {
        return Result<I2Acceptance>(ownership.error(), ownership.message());
    }

    Status replay = authority_.rememberReplay(token);
    if (!replay.ok()) {
        return Result<I2Acceptance>(replay.error(), replay.message());
    }

    if (contexts_.findByLocalTag(token.responder_tag) != nullptr) {
        return Result<I2Acceptance>(ProtocolError::ContextTagCollision,
                                   "Responder Context Tag is already bound");
    }

    LocatorListOption local_locators = local_locator_provider_(message.ulid_pair.responder);
    Context context;
    context.phase = ContextPhase::Established;
    context.local_ulid = message.ulid_pair.responder;
    context.peer_ulid = message.ulid_pair.initiator;
    context.local_tag = token.responder_tag;
    context.peer_tag = token.initiator_tag;
    context.initiator_nonce = token.initiator_nonce;
    context.responder_nonce = token.responder_nonce;
    context.local_locators = local_locators;
    context.peer_locators = message.locator_list;
    context.established_at = clock_.nowSeconds();
    context.last_activity = context.established_at;

    Status inserted = contexts_.insert(context);
    if (!inserted.ok()) {
        return Result<I2Acceptance>(inserted.error(), inserted.message());
    }

    ShimMessage reply;
    reply.type = MessageType::R2;
    reply.context_tag = context.local_tag;
    reply.initiator_nonce = context.initiator_nonce;
    reply.responder_nonce = context.responder_nonce;
    reply.options = buildHandshakeOptions(message.ulid_pair, &local_locators, nullptr);

    Result<Bytes> encoded = encodeMessage(reply);
    if (!encoded.ok()) {
        return Result<I2Acceptance>(encoded.error(), encoded.message());
    }

    I2Acceptance acceptance;
    acceptance.r2 = encoded.take();
    acceptance.context = context;
    acceptance.envelope.source = context.local_ulid;
    acceptance.envelope.destination = context.peer_ulid;
    acceptance.envelope.shim = acceptance.r2;
    return acceptance;
}

} // namespace shim6
