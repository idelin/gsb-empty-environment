#include "shim6/update.hpp"

#include <utility>

namespace shim6 {

LocatorUpdateEngine::LocatorUpdateEngine(LocatorOwnershipCallback ownership,
                                         RandomSource& random, Clock& clock)
    : ownership_(std::move(ownership)), random_(random), clock_(clock) {}

std::uint32_t LocatorUpdateEngine::nextRequestNonce() {
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::uint32_t nonce = random_.nextU32();
        if (nonce != 0 && outstanding_.find(nonce) == outstanding_.end()) {
            return nonce;
        }
    }
    return static_cast<std::uint32_t>(clock_.nowSeconds() & 0xffffffffU) | 1U;
}

Result<Bytes> LocatorUpdateEngine::buildUpdateRequest(Context& context,
                                                      const LocatorListOption& new_locators,
                                                      std::uint32_t request_nonce) {
    if (context.phase != ContextPhase::Established) {
        return Result<Bytes>(ProtocolError::StateViolation,
                             "Locator Update requires ESTABLISHED context");
    }
    if (new_locators.locators.empty()) {
        return Result<Bytes>(ProtocolError::InvalidLocatorList, "update Locator List is empty");
    }
    if (new_locators.generation < context.local_locators.generation) {
        return Result<Bytes>(ProtocolError::GenerationRollback,
                             "local Locator List generation moved backwards");
    }
    Status ownership = ownership_(context.local_ulid, new_locators);
    if (!ownership.ok()) {
        return Result<Bytes>(ownership.error(), ownership.message());
    }

    std::uint32_t nonce = request_nonce != 0 ? request_nonce : nextRequestNonce();
    if (request_nonce == 0) {
        outstanding_.emplace(nonce, clock_.nowSeconds());
    }

    ShimMessage message;
    message.type = MessageType::UpdateRequest;
    message.context_tag = context.peer_tag;
    message.request_nonce = nonce;
    message.options.push_back(Option{
        static_cast<std::uint8_t>(OptionType::LocatorList),
        encodeLocatorListData(new_locators)});
    return encodeMessage(message);
}

Result<UpdateReceiveOutcome> LocatorUpdateEngine::handleUpdateRequest(
    Context& context, const PacketEnvelope& packet) {
    Result<ShimMessage> decoded = decodeMessage(packet.shim);
    if (!decoded.ok()) {
        return Result<UpdateReceiveOutcome>(decoded.error(), decoded.message());
    }
    ShimMessage message = decoded.take();
    if (message.type != MessageType::UpdateRequest) {
        return Result<UpdateReceiveOutcome>(ProtocolError::StateViolation,
                                            "expected Update Request");
    }
    if (message.context_tag != context.local_tag) {
        return Result<UpdateReceiveOutcome>(ProtocolError::ContextTagCollision,
                                            "Update Request tag does not match local context");
    }
    if (context.phase != ContextPhase::Established) {
        return Result<UpdateReceiveOutcome>(ProtocolError::StateViolation,
                                            "Update before ESTABLISHED state");
    }
    if (message.request_nonce == 0) {
        return Result<UpdateReceiveOutcome>(ProtocolError::NonceMismatch,
                                            "Update Request Nonce is zero");
    }
    if (!message.has_locator_list) {
        return Result<UpdateReceiveOutcome>(ProtocolError::MissingOption,
                                             "Update Request lacks Locator List");
    }

    Status ownership = ownership_(context.peer_ulid, message.locator_list);
    if (!ownership.ok()) {
        return Result<UpdateReceiveOutcome>(ownership.error(), ownership.message());
    }
    if (message.locator_list.generation < context.peer_locators.generation) {
        return Result<UpdateReceiveOutcome>(ProtocolError::GenerationRollback,
                                             "peer Locator List generation moved backwards");
    }

    context.peer_locators = message.locator_list;
    context.last_activity = clock_.nowSeconds();

    ShimMessage acknowledgement;
    acknowledgement.type = MessageType::UpdateAcknowledgement;
    acknowledgement.context_tag = context.peer_tag;
    acknowledgement.request_nonce = message.request_nonce;
    Result<Bytes> ack_wire = encodeMessage(acknowledgement);
    if (!ack_wire.ok()) {
        return Result<UpdateReceiveOutcome>(ack_wire.error(), ack_wire.message());
    }

    UpdateReceiveOutcome outcome;
    outcome.acknowledgement = ack_wire.take();
    outcome.request_nonce = message.request_nonce;
    outcome.generation = message.locator_list.generation;
    outcome.envelope.source = context.local_ulid;
    outcome.envelope.destination = context.peer_ulid;
    outcome.envelope.shim = outcome.acknowledgement;
    return outcome;
}

Status LocatorUpdateEngine::handleUpdateAcknowledgement(Context& context,
                                                         const PacketEnvelope& packet) {
    Result<ShimMessage> decoded = decodeMessage(packet.shim);
    if (!decoded.ok()) {
        return Status::failure(decoded.error(), decoded.message());
    }
    ShimMessage message = decoded.take();
    if (message.type != MessageType::UpdateAcknowledgement) {
        return Status::failure(ProtocolError::StateViolation, "expected Update Acknowledgement");
    }
    if (message.context_tag != context.local_tag) {
        return Status::failure(ProtocolError::ContextTagCollision,
                               "Update Acknowledgement tag does not match local context");
    }
    auto it = outstanding_.find(message.request_nonce);
    if (it == outstanding_.end()) {
        return Status::failure(ProtocolError::NonceMismatch,
                                "Update Acknowledgement references unknown Request Nonce");
    }
    outstanding_.erase(it);
    context.last_activity = clock_.nowSeconds();
    return Status::success();
}

bool LocatorUpdateEngine::hasOutstandingRequest(std::uint32_t request_nonce) const {
    return outstanding_.find(request_nonce) != outstanding_.end();
}

} // namespace shim6
