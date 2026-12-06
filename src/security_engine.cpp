#include "gpon/security_engine.hpp"

#include <utility>

namespace gponsec {

GponSecurityEngine::GponSecurityEngine(EngineConfig config)
    : config_(std::move(config)), sfcMonitor_(config_.sfcPolicy) {}

void GponSecurityEngine::provisionPort(uint16_t portId, PortSecurity security) {
    portPolicy_.authorize(portId, security);
}

SfcDecision GponSecurityEngine::observeSuperframe(uint32_t sfc) {
    SfcDecision decision = sfcMonitor_.observe(sfc);
    if (decision.accepted()) {
        lastObservedSfc_ = decision.sfc;
        hasObservedSfc_ = true;
    }
    return decision;
}

void GponSecurityEngine::syncDataCipherToActiveKey() {
    if (keyManager_.hasActiveKey()) {
        dataCipher_.rekey(keyManager_.activeSlot().keyBytes(),
                          keyManager_.generation());
    } else {
        dataCipher_.clearKey();
    }
}

Result<KeySwitchEvent> GponSecurityEngine::beginGtcFrame(uint32_t sfc) {
    const SfcDecision decision = observeSuperframe(sfc);
    if (!decision.accepted()) {
        GponError error = GponError::InternalError;
        switch (decision.verdict) {
            case SfcVerdict::Replayed:
                error = GponError::ReplayDetected;
                break;
            case SfcVerdict::StaleCounter:
                error = GponError::CounterStale;
                break;
            case SfcVerdict::WrapAnomaly:
                error = GponError::CounterWrapAnomaly;
                break;
            case SfcVerdict::JumpTooLarge:
                error = GponError::CounterJumpTooLarge;
                break;
            default:
                error = GponError::InternalError;
                break;
        }
        return Result<KeySwitchEvent>::fail(
            error, std::string("SFC ") + std::to_string(decision.sfc) +
                       " rejected: " + SfcDecision::name(decision.verdict));
    }

    const KeySwitchEvent event = keyManager_.onFrame(decision.sfc);
    if (event.switched) {
        syncDataCipherToActiveKey();
    }
    return Result<KeySwitchEvent>::ok(event);
}

bool GponSecurityEngine::addressedToThisEngine(const ploam::Message& message,
                                                PloamDirection direction) const {
    if (config_.role == EngineRole::Onu && direction == PloamDirection::Downstream) {
        return message.onuId == config_.onuId ||
               message.onuId == ploam::BROADCAST_ONU_ID;
    }
    if (config_.role == EngineRole::Olt && direction == PloamDirection::Upstream) {
        return message.onuId == config_.onuId;
    }
    return false;
}

Result<std::vector<ploam::Message>> GponSecurityEngine::handlePloamRaw(
        const uint8_t* raw13, PloamDirection direction) {
    const ploam::DecodeResult decoded = ploam::decode(raw13, ploam::MESSAGE_SIZE);
    if (!decoded.wellFormed) {
        return Result<std::vector<ploam::Message>>::fail(
            GponError::MalformedMessage, "PLOAM field is not 13 octets");
    }
    if (!decoded.crcValid) {
        return Result<std::vector<ploam::Message>>::fail(
            GponError::CrcMismatch, "PLOAM CRC-8 validation failed");
    }
    return handlePloam(decoded.message, direction);
}

Result<std::vector<ploam::Message>> GponSecurityEngine::handlePloam(
        const ploam::Message& message, PloamDirection direction) {
    const bool roleMatches =
        (config_.role == EngineRole::Onu && direction == PloamDirection::Downstream) ||
        (config_.role == EngineRole::Olt && direction == PloamDirection::Upstream);
    if (!roleMatches) {
        return Result<std::vector<ploam::Message>>::fail(
            GponError::WrongDirection,
            "engine role/direction mismatch for PLOAM message type " +
                std::to_string(message.type));
    }
    if (!addressedToThisEngine(message, direction)) {
        // Broadcast channel carries messages for other ONUs; ignore silently.
        return Result<std::vector<ploam::Message>>::ok({});
    }

    // Downstream and upstream PLOAM type spaces are independent tables in
    // G.984.3, so dispatch per direction (numeric codes may overlap).
    if (direction == PloamDirection::Downstream) {
        switch (message.type) {
            case ploam::TYPE_DOWNSTREAM_REQUEST_KEY:
                return handleOnuDownstreamKeyRequest(message);
            case ploam::TYPE_DOWNSTREAM_KEY_SWITCHING_TIME:
                return handleOnuDownstreamSwitchTime(message);
            case ploam::TYPE_DOWNSTREAM_ENCRYPTED_PORT_ID:
                return handleEncryptedPortId(message);
            default:
                // Other PLOAM message types (activation, ranging, OMCC
                // setup...) are handled by the TC stack's own dispatcher.
                return Result<std::vector<ploam::Message>>::ok({});
        }
    }

    switch (message.type) {
        case ploam::TYPE_UPSTREAM_ENCRYPTION_KEY:
            return handleOltUpstreamKeyFragment(message);
        case ploam::TYPE_UPSTREAM_ACKNOWLEDGE: {
            uint8_t referencedType = 0;
            uint8_t keyIndex = 0;
            if (ploam::parseAcknowledge(message, referencedType, keyIndex)) {
                keyManager_.noteAcknowledge(referencedType, keyIndex);
            }
            return Result<std::vector<ploam::Message>>::ok({});
        }
        default:
            return Result<std::vector<ploam::Message>>::ok({});
    }
}

Result<std::vector<ploam::Message>> GponSecurityEngine::handleOnuDownstreamKeyRequest(
        const ploam::Message& /*message*/) {
    // Repeated Request_Key copies must not make the ONU generate a new key:
    // re-emit the fragments of the key already held in the shadow register.
    const KeyPhase phase = keyManager_.phase();
    if ((phase == KeyPhase::ShadowReady || phase == KeyPhase::SwitchScheduled) &&
        keyManager_.shadowSlot().valid()) {
        const Key128& key = keyManager_.shadowSlot().keyBytes();
        std::array<uint8_t, ploam::KEY_PART_SIZE> first{};
        std::array<uint8_t, ploam::KEY_PART_SIZE> second{};
        ploam::splitKey(key, first, second);
        const uint8_t index = keyManager_.pendingKeyIndex();
        std::vector<ploam::Message> replies;
        replies.push_back(ploam::buildEncryptionKeyFragment(
            config_.onuId, index, ploam::KEY_FRAGMENT_FIRST, first));
        replies.push_back(ploam::buildEncryptionKeyFragment(
            config_.onuId, index, ploam::KEY_FRAGMENT_SECOND, second));
        return Result<std::vector<ploam::Message>>::ok(std::move(replies));
    }

    const Key128 generated = config_.keyGenerator();
    if (isAllZero(generated.data(), generated.size())) {
        return Result<std::vector<ploam::Message>>::fail(
            GponError::RngFailure, "key generator produced an all-zero key");
    }

    const uint8_t index = keyManager_.onuAcceptGeneratedKey(generated);
    std::array<uint8_t, ploam::KEY_PART_SIZE> first{};
    std::array<uint8_t, ploam::KEY_PART_SIZE> second{};
    ploam::splitKey(generated, first, second);

    std::vector<ploam::Message> replies;
    replies.reserve(2);
    replies.push_back(ploam::buildEncryptionKeyFragment(
        config_.onuId, index, ploam::KEY_FRAGMENT_FIRST, first));
    replies.push_back(ploam::buildEncryptionKeyFragment(
        config_.onuId, index, ploam::KEY_FRAGMENT_SECOND, second));
    return Result<std::vector<ploam::Message>>::ok(std::move(replies));
}

Result<std::vector<ploam::Message>> GponSecurityEngine::handleOltUpstreamKeyFragment(
        const ploam::Message& message) {
    ploam::KeyFragment fragment;
    if (!ploam::parseEncryptionKeyFragment(message, fragment)) {
        return Result<std::vector<ploam::Message>>::fail(
            GponError::MalformedMessage, "invalid Encryption_Key fragment");
    }
    const Status status = keyManager_.oltCollectFragment(fragment);
    if (!status.ok()) {
        return Result<std::vector<ploam::Message>>::fail(status.code, status.detail);
    }
    return Result<std::vector<ploam::Message>>::ok({});
}

Result<std::vector<ploam::Message>> GponSecurityEngine::handleOnuDownstreamSwitchTime(
        const ploam::Message& message) {
    uint8_t keyIndex = 0;
    uint32_t targetSfc = 0;
    if (!ploam::parseKeySwitchingTime(message, keyIndex, targetSfc)) {
        return Result<std::vector<ploam::Message>>::fail(
            GponError::MalformedMessage, "invalid Key_Switching_Time");
    }
    const uint32_t currentSfc = hasObservedSfc_ ? lastObservedSfc_ : 0;
    const SwitchTimeAcceptance acceptance =
        keyManager_.onuReceiveSwitchTime(keyIndex, targetSfc, currentSfc);
    if (!acceptance.status.ok()) {
        return Result<std::vector<ploam::Message>>::fail(
            acceptance.status.code, acceptance.status.detail);
    }

    // The ONU acknowledges every received SwitchTime copy; the state machine
    // deduplicates the activation itself.
    std::vector<ploam::Message> replies;
    replies.push_back(ploam::buildAcknowledge(
        config_.onuId, ploam::TYPE_DOWNSTREAM_KEY_SWITCHING_TIME, keyIndex));
    return Result<std::vector<ploam::Message>>::ok(std::move(replies));
}

Result<std::vector<ploam::Message>> GponSecurityEngine::handleEncryptedPortId(
        const ploam::Message& message) {
    std::vector<std::pair<uint16_t, bool>> ports;
    if (!ploam::parseEncryptedPortId(message, ports)) {
        return Result<std::vector<ploam::Message>>::fail(
            GponError::MalformedMessage, "invalid Encrypted_Port_ID content");
    }
    portPolicy_.applyEncryptedPortList(ports);
    return Result<std::vector<ploam::Message>>::ok({});
}

Result<ploam::Message> GponSecurityEngine::oltStartKeyExchange(uint8_t requestId) {
    const Status status = keyManager_.oltBeginExchange();
    if (!status.ok()) {
        return Result<ploam::Message>::fail(status.code, status.detail);
    }
    return Result<ploam::Message>::ok(
        ploam::buildRequestKey(config_.onuId, requestId));
}

Result<ploam::Message> GponSecurityEngine::oltScheduleKeySwitch(uint32_t currentSfc,
                                                                 uint32_t targetSfc) {
    uint32_t target = targetSfc;
    if (target == UINT32_MAX) {
        target = KeyActivationManager::scheduleTarget(currentSfc, config_.switchLeadFrames);
    } else {
        target &= GPON_SFC_MASK;
    }
    const uint8_t keyIndex = keyManager_.pendingKeyIndex();
    const Status status = keyManager_.oltScheduleSwitch(keyIndex, currentSfc, target);
    if (!status.ok()) {
        return Result<ploam::Message>::fail(status.code, status.detail);
    }
    return Result<ploam::Message>::ok(
        ploam::buildKeySwitchingTime(config_.onuId, keyIndex, target));
}

Result<std::vector<uint8_t>> GponSecurityEngine::cryptGemPayload(
        uint16_t portId, const uint8_t* payload, size_t length,
        const GemCounterContext& context) {
    return cryptChecked(portId, payload, length, context);
}

Result<std::vector<uint8_t>> GponSecurityEngine::encryptGemPayload(
        uint16_t portId, const uint8_t* payload, size_t length,
        const GemCounterContext& context) {
    return cryptChecked(portId, payload, length, context);
}

Result<std::vector<uint8_t>> GponSecurityEngine::decryptGemPayload(
        uint16_t portId, const uint8_t* payload, size_t length,
        const GemCounterContext& context) {
    return cryptChecked(portId, payload, length, context);
}

Result<std::vector<uint8_t>> GponSecurityEngine::encryptGemPayload(
        uint16_t portId, const std::vector<uint8_t>& payload,
        const GemCounterContext& context) {
    return encryptGemPayload(portId, payload.data(), payload.size(), context);
}

Result<std::vector<uint8_t>> GponSecurityEngine::decryptGemPayload(
        uint16_t portId, const std::vector<uint8_t>& payload,
        const GemCounterContext& context) {
    return decryptGemPayload(portId, payload.data(), payload.size(), context);
}

Result<std::vector<uint8_t>> GponSecurityEngine::cryptChecked(
        uint16_t portId, const uint8_t* payload, size_t length,
        const GemCounterContext& context) {
    const Status authorization = portPolicy_.checkIngress(portId);
    if (!authorization.ok()) {
        return Result<std::vector<uint8_t>>::fail(authorization.code,
                                                    authorization.detail);
    }
    if (length == 0 || payload == nullptr) {
        return Result<std::vector<uint8_t>>::ok(std::vector<uint8_t>{});
    }

    const PortSecurity security = portPolicy_.securityOf(portId);
    if (security == PortSecurity::Plain) {
        return Result<std::vector<uint8_t>>::ok(
            std::vector<uint8_t>(payload, payload + length));
    }

    if (!dataCipher_.hasKey()) {
        return Result<std::vector<uint8_t>>::fail(
            GponError::NoActiveKey,
            "GEM port " + std::to_string(portId) +
                " is encrypted but no key is active at this frame");
    }
    return Result<std::vector<uint8_t>>::ok(
        dataCipher_.crypt(payload, length, context));
}

std::vector<ploam::Message> repeatPloam(const ploam::Message& message, unsigned copies) {
    std::vector<ploam::Message> result;
    result.reserve(copies);
    for (unsigned i = 0; i < copies; ++i) {
        result.push_back(message);
    }
    return result;
}

} // namespace gponsec
