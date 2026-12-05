#include "someipsec/security_gateway.hpp"

#include <algorithm>

namespace someipsec {

Sha256Digest computeSdTag(const HmacKey& key, const Byte* protectedBytes,
                          std::size_t protectedSize) {
    return HmacSha256::compute(key.data(), key.size(), protectedBytes,
                               protectedSize);
}

SecurityGateway::SecurityGateway(GatewayConfig config)
    : config_(std::move(config)), tpManager_(config_.tpLimits) {}

void SecurityGateway::registerSource(std::uint32_t clientId, HmacKey key) {
    sourceKeys_[clientId] = std::move(key);
}

void SecurityGateway::authorizeOffer(std::uint32_t clientId,
                                     std::uint16_t serviceId,
                                     std::uint16_t instanceId) {
    offerPolicy_[clientId].push_back(
        AuthorizedService{serviceId, instanceId});
}

const HmacKey* SecurityGateway::lookupKey(std::uint32_t clientId) const
    noexcept {
    auto iterator = sourceKeys_.find(clientId);
    if (iterator != sourceKeys_.end()) {
        return &iterator->second;
    }
    if (!config_.preSharedKey.empty()) {
        return &config_.preSharedKey;
    }
    return nullptr;
}

bool SecurityGateway::isOfferAuthorized(std::uint32_t clientId,
                                        const SdEntry& entry) const {
    auto iterator = offerPolicy_.find(clientId);
    if (iterator == offerPolicy_.end()) {
        return false;
    }
    for (const AuthorizedService& allowed : iterator->second) {
        if (allowed.serviceId != entry.serviceId) {
            continue;
        }
        if (allowed.instanceId == 0xFFFFU ||
            allowed.instanceId == entry.instanceId) {
            return true;
        }
    }
    return false;
}

Result<ValidatedMessage> SecurityGateway::processDatagram(
    const Byte* datagram, std::size_t size) {
    if (datagram == nullptr || size == 0U) {
        return SecError::Truncated;
    }

    Result<SomeIpHeader> headerResult = parseSomeIpHeader(datagram, size);
    if (!headerResult.ok()) {
        return headerResult.error();
    }
    SomeIpHeader header = headerResult.value();

    std::vector<Byte> complete;
    if (header.isTp()) {
        Result<TpProcessResult> tpResult =
            tpManager_.process(datagram, size);
        if (!tpResult.ok()) {
            return tpResult.error();
        }
        if (tpResult.value().pending) {
            return ValidatedMessage{};
        }
        complete = std::move(tpResult.value().datagram);

        Result<SomeIpHeader> rebuilt =
            parseSomeIpHeader(complete.data(), complete.size());
        if (!rebuilt.ok()) {
            return rebuilt.error();
        }
        header = rebuilt.value();
    } else {
        complete.assign(datagram, datagram + size);
    }

    return validateComplete(header, complete);
}

Result<ValidatedMessage> SecurityGateway::validateComplete(
    SomeIpHeader header, const std::vector<Byte>& datagram) {
    if (!header.isServiceDiscovery()) {
        Result<void> sessionResult = sessions_.checkRpcSession(
            header.serviceId, header.clientId, header.sessionId);
        if (!sessionResult.ok()) {
            return sessionResult.error();
        }
        return ValidatedMessage{header, datagram, false, SdMessage{}};
    }

    constexpr std::size_t kSdPayloadOffset = 16U;
    const Byte* sdPayload = datagram.data() + kSdPayloadOffset;
    const std::size_t sdPayloadSize = datagram.size() - kSdPayloadOffset;

    Result<SdMessage> sdResult = parseSdPayload(sdPayload, sdPayloadSize);
    if (!sdResult.ok()) {
        return sdResult.error();
    }
    SdMessage sd = sdResult.value();

    const HmacKey* key = lookupKey(header.clientId);
    if (key == nullptr) {
        return SecError::UnknownSource;
    }

    // Authentication precedes state mutation so forged packets cannot poison
    // freshness/session state.
    const std::size_t protectedSize = datagram.size() - kSdAuthTagSize;
    const Sha256Digest expectedTag =
        computeSdTag(*key, datagram.data(), protectedSize);
    if (!constantTimeEquals(expectedTag.data(), sd.authenticationTag.data(),
                            kSdAuthTagSize)) {
        return SecError::BadMac;
    }

    for (const SdEntry& entry : sd.entries) {
        if (entry.isOffer() && !isOfferAuthorized(header.clientId, entry)) {
            return SecError::UnauthorizedOffer;
        }
    }

    Result<void> sessionResult = sessions_.checkSdSession(
        header.clientId, sd.reboot, sd.freshnessCounter);
    if (!sessionResult.ok()) {
        return sessionResult.error();
    }

    return ValidatedMessage{header, datagram, true, std::move(sd)};
}

}  // namespace someipsec
