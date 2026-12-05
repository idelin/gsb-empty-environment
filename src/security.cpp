#include "rplsec/security.hpp"

#include <algorithm>
#include <random>

namespace rplsec {

RplSecurityEngine::RplSecurityEngine() : defaultPolicy_() {}

void RplSecurityEngine::setDefaultPolicy(const SecurityPolicy& policy) {
    defaultPolicy_ = policy;
}

void RplSecurityEngine::setInstancePolicy(std::uint8_t instanceId,
                                           const SecurityPolicy& policy) {
    policies_[instanceId] = policy;
}

bool RplSecurityEngine::registerKey(const SourceId& source,
                                    std::uint8_t keyIndex,
                                    const Aes128Key& key,
                                    ErrorCode& error) {
    const KeyId id{source, keyIndex};
    if (keys_.find(id) != keys_.end()) {
        error = ErrorCode::KeyAlreadyRegistered;
        return false;
    }
    KeyEntry entry;
    entry.key = key;
    keys_.emplace(id, entry);
    error = ErrorCode::Ok;
    return true;
}

bool RplSecurityEngine::rotateKey(const SourceId& source,
                                  std::uint8_t keyIndex,
                                  const Aes128Key& key,
                                  ErrorCode& error) {
    const KeyId id{source, keyIndex};
    KeyEntry entry;
    entry.key = key;
    keys_[id] = entry;
    replay_.erase(id);
    pendingCc_.erase(id);
    error = ErrorCode::Ok;
    return true;
}

bool RplSecurityEngine::revokeKey(const SourceId& source,
                                  std::uint8_t keyIndex, ErrorCode& error) {
    const KeyId id{source, keyIndex};
    auto iterator = keys_.find(id);
    if (iterator == keys_.end()) {
        error = ErrorCode::KeyNotFound;
        return false;
    }
    iterator->second.revoked = true;
    pendingCc_.erase(id);
    error = ErrorCode::Ok;
    return true;
}

bool RplSecurityEngine::eraseKey(const SourceId& source,
                                 std::uint8_t keyIndex) {
    const KeyId id{source, keyIndex};
    const bool erased = keys_.erase(id) != 0U;
    replay_.erase(id);
    pendingCc_.erase(id);
    return erased;
}

bool RplSecurityEngine::rekeyRequired(const SourceId& source,
                                      std::uint8_t keyIndex) const {
    const KeyId id{source, keyIndex};
    auto iterator = keys_.find(id);
    return iterator != keys_.end() && iterator->second.rekeyRequired;
}

void RplSecurityEngine::clearRekeyRequired(const SourceId& source,
                                           std::uint8_t keyIndex) {
    const KeyId id{source, keyIndex};
    auto iterator = keys_.find(id);
    if (iterator != keys_.end()) {
        iterator->second.rekeyRequired = false;
    }
}

void RplSecurityEngine::setNonceGenerator(NonceGenerator generator) {
    nonceGenerator_ = std::move(generator);
}

bool RplSecurityEngine::seal(RplControlMessage message,
                             const SourceId& localSource,
                             const SourceId& peer, std::uint8_t keyIndex,
                             std::vector<std::uint8_t>& packet,
                             ErrorCode& error) {
    KeyEntry* entry = nullptr;
    if (!keyFor(peer, keyIndex, entry, error)) {
        return false;
    }
    if (entry->rekeyRequired || message.security.counter == 0xFFFFFFFFU) {
        if (!entry->rekeyRequired) {
            entry->rekeyRequired = true;
            ++stats_.rekeyEvents;
        }
        error = ErrorCode::CounterExhausted;
        return false;
    }
    if (!checkSecurityPolicy(message, error)) {
        return false;
    }

    message.security.keyIndex = keyIndex;
    return SecureRplCodec::seal(message, entry->key, localSource, packet,
                                error);
}

bool RplSecurityEngine::makeCcRequest(
    const SourceId& localSource, const SourceId& peer,
    std::uint8_t keyIndex, SecurityLevel level, std::uint32_t counter,
    std::vector<std::uint8_t>& packet, CcNonce& nonce, ErrorCode& error) {
    nonce = nextNonce();
    RplControlMessage message;
    message.code = ControlCode::ConsistencyCheck;
    message.security.level = level;
    message.security.kim = KeyIdMode::GroupKeyIndex;
    message.security.counter = counter;
    message.security.keyIndex = keyIndex;
    message.cc.response = false;
    message.cc.nonce = nonce;

    if (!seal(message, localSource, peer, keyIndex, packet, error)) {
        return false;
    }
    PendingCc& pending = pendingCc_[KeyId{peer, keyIndex}];
    pending.active = true;
    pending.nonce = nonce;
    error = ErrorCode::Ok;
    return true;
}

bool RplSecurityEngine::makeCcResponse(
    const SourceId& localSource, const SourceId& peer,
    std::uint8_t keyIndex, SecurityLevel level, std::uint32_t counter,
    const CcNonce& requestNonce, std::vector<std::uint8_t>& packet,
    ErrorCode& error) {
    RplControlMessage message;
    message.code = ControlCode::ConsistencyCheck;
    message.security.level = level;
    message.security.kim = KeyIdMode::GroupKeyIndex;
    message.security.counter = counter;
    message.security.keyIndex = keyIndex;
    message.cc.response = true;
    message.cc.nonce = requestNonce;
    return seal(message, localSource, peer, keyIndex, packet, error);
}

ReceiveOutcome RplSecurityEngine::receive(const SourceId& peer,
                                          const std::uint8_t* data,
                                          std::size_t length) {
    ReceiveOutcome outcome;
    ++stats_.received;
    if (data == nullptr || length < 4U) {
        recordRejection(outcome, ErrorCode::PacketTooShort);
        return outcome;
    }
    if (data[0] != kIcmpv6RplType) {
        recordRejection(outcome, ErrorCode::InvalidIcmpType);
        return outcome;
    }

    const ControlCode code = static_cast<ControlCode>(data[1]);
    if (!isKnownControlCode(code)) {
        recordRejection(outcome, ErrorCode::UnsupportedControlCode);
        return outcome;
    }
    if (!isSecureControlCode(code)) {
        return receiveUnsecure(data, length);
    }

    SecuritySection security;
    std::size_t securityLength = 0;
    if (!SecureRplCodec::parseSecuritySection(
            data + 4U, length - 4U, security, securityLength,
            outcome.error)) {
        recordRejection(outcome, outcome.error);
        return outcome;
    }

    KeyEntry* entry = nullptr;
    if (!keyFor(peer, security.keyIndex, entry, outcome.error)) {
        recordRejection(outcome, outcome.error);
        return outcome;
    }
    if (entry->rekeyRequired) {
        outcome.rekeyRequired = true;
        recordRejection(outcome, ErrorCode::CounterExhausted);
        return outcome;
    }

    if (!SecureRplCodec::open(data, length, entry->key, peer,
                              outcome.message, outcome.error)) {
        if (outcome.error == ErrorCode::AuthenticationFailed) {
            ++stats_.authenticationFailures;
        }
        recordRejection(outcome, outcome.error);
        return outcome;
    }
    outcome.authenticated = true;

    if (outcome.message.security.counter == 0xFFFFFFFFU) {
        entry->rekeyRequired = true;
        outcome.rekeyRequired = true;
        ++stats_.rekeyEvents;
        recordRejection(outcome, ErrorCode::CounterExhausted);
        return outcome;
    }

    if (!checkSecurityPolicy(outcome.message, outcome.error)) {
        recordRejection(outcome, outcome.error);
        return outcome;
    }

    const KeyId id{peer, security.keyIndex};
    if (code == ControlCode::ConsistencyCheck) {
        if (outcome.message.cc.response) {
            auto pendingIterator = pendingCc_.find(id);
            if (pendingIterator == pendingCc_.end() ||
                !pendingIterator->second.active) {
                recordRejection(outcome, ErrorCode::CcNotPending);
                return outcome;
            }
            if (!constantTimeEqual(
                    pendingIterator->second.nonce.data(),
                    outcome.message.cc.nonce.data(),
                    outcome.message.cc.nonce.size())) {
                recordRejection(outcome, ErrorCode::CcNonceMismatch);
                return outcome;
            }
            ReplayWindow& window = replay_[id];
            window.reset(outcome.message.security.counter);
            pendingIterator->second.active = false;
            outcome.ccReset = true;
            outcome.accepted = true;
            ++stats_.accepted;
            return outcome;
        }

        ReplayWindow& window = replay_[id];
        if (!window.checkAndAdvance(
                outcome.message.security.counter)) {
            outcome.replayRejected = true;
            outcome.needsCcResync = true;
            ++stats_.replayDrops;
            recordRejection(outcome, ErrorCode::ReplayDetected);
            return outcome;
        }
        outcome.ccRequestSeen = true;
        outcome.accepted = true;
        ++stats_.accepted;
        return outcome;
    }

    ReplayWindow& window = replay_[id];
    if (!window.checkAndAdvance(outcome.message.security.counter)) {
        outcome.replayRejected = true;
        outcome.needsCcResync = true;
        ++stats_.replayDrops;
        recordRejection(outcome, ErrorCode::ReplayDetected);
        return outcome;
    }

    if (code == ControlCode::SecureDio) {
        if (!checkDio(outcome)) {
            recordRejection(outcome, outcome.error);
            return outcome;
        }
    }

    outcome.accepted = true;
    ++stats_.accepted;
    return outcome;
}

void RplSecurityEngine::recordRejection(ReceiveOutcome& outcome,
                                        ErrorCode error) {
    outcome.accepted = false;
    outcome.error = error;
    ++stats_.rejected;
    const std::size_t index = static_cast<std::size_t>(error);
    if (index < stats_.byReason.size()) {
        ++stats_.byReason[index];
    }
    if (error == ErrorCode::PlaintextNotAllowed ||
        error == ErrorCode::SecurityDowngrade) {
        ++stats_.downgradeDrops;
    }
}

const SecurityPolicy&
RplSecurityEngine::policyFor(const RplControlMessage& message) const {
    std::uint8_t instanceId = 0;
    bool hasInstance = false;
    switch (message.code) {
    case ControlCode::Dio:
    case ControlCode::SecureDio:
        instanceId = message.dio.instanceId;
        hasInstance = true;
        break;
    case ControlCode::Dao:
    case ControlCode::SecureDao:
        instanceId = message.dao.instanceId;
        hasInstance = true;
        break;
    case ControlCode::DaoAck:
    case ControlCode::SecureDaoAck:
        instanceId = message.daoAck.instanceId;
        hasInstance = true;
        break;
    case ControlCode::Dis:
    case ControlCode::SecureDis:
    case ControlCode::ConsistencyCheck:
        break;
    }
    if (hasInstance) {
        auto iterator = policies_.find(instanceId);
        if (iterator != policies_.end()) {
            return iterator->second;
        }
    }
    return defaultPolicy_;
}

bool RplSecurityEngine::checkSecurityPolicy(
    const RplControlMessage& message, ErrorCode& error) const {
    if (!isSecureControlCode(message.code)) {
        error = ErrorCode::PlaintextNotAllowed;
        return false;
    }
    const SecurityPolicy& policy = policyFor(message);
    const std::uint8_t level =
        static_cast<std::uint8_t>(message.security.level);
    if (level < static_cast<std::uint8_t>(policy.minimumLevel)) {
        error = ErrorCode::SecurityDowngrade;
        return false;
    }
    if (policy.requireConfidentiality &&
        !isConfidential(message.security.level)) {
        error = ErrorCode::SecurityDowngrade;
        return false;
    }
    const std::uint8_t kim =
        static_cast<std::uint8_t>(message.security.kim);
    if ((policy.allowedKeyModes &
         static_cast<std::uint8_t>(1U << kim)) == 0U) {
        error = ErrorCode::SecurityDowngrade;
        return false;
    }
    error = ErrorCode::Ok;
    return true;
}

bool RplSecurityEngine::checkDio(ReceiveOutcome& outcome) {
    const DioObject& dio = outcome.message.dio;
    const SecurityPolicy& policy = policyFor(outcome.message);
    if (dio.rank == kInfiniteRank) {
        outcome.error = ErrorCode::InfiniteRank;
        return false;
    }
    if (dio.rank > policy.maximumRank ||
        dio.rank < policy.minimumRank) {
        outcome.error = ErrorCode::InvalidRank;
        return false;
    }
    if (!policy.enforceLollipopVersion) {
        return true;
    }

    const DodagVersionKey key{dio.instanceId, dio.dodagId};
    auto iterator = versions_.find(key);
    if (iterator == versions_.end()) {
        versions_.emplace(key, dio.versionNumber);
        return true;
    }
    const LollipopOrder order =
        compareLollipop(dio.versionNumber, iterator->second);
    if (order == LollipopOrder::Older ||
        order == LollipopOrder::Invalid) {
        outcome.error = ErrorCode::VersionRegression;
        return false;
    }
    if (order == LollipopOrder::Newer) {
        iterator->second = dio.versionNumber;
    }
    return true;
}

ReceiveOutcome RplSecurityEngine::receiveUnsecure(
    const std::uint8_t* data, std::size_t length) {
    ReceiveOutcome outcome;
    if (!decodeUnsecureControl(data, length, outcome.message,
                               outcome.error)) {
        recordRejection(outcome, outcome.error);
        return outcome;
    }

    const SecurityPolicy& policy = policyFor(outcome.message);
    if (policy.secureRequired) {
        recordRejection(outcome, ErrorCode::PlaintextNotAllowed);
        return outcome;
    }
    if ((outcome.message.code == ControlCode::Dio) &&
        !checkDio(outcome)) {
        recordRejection(outcome, outcome.error);
        return outcome;
    }

    outcome.accepted = true;
    ++stats_.accepted;
    return outcome;
}

bool RplSecurityEngine::keyFor(const SourceId& peer,
                               std::uint8_t keyIndex, KeyEntry*& entry,
                               ErrorCode& error) {
    const KeyId id{peer, keyIndex};
    auto iterator = keys_.find(id);
    if (iterator == keys_.end()) {
        entry = nullptr;
        error = ErrorCode::UnknownKey;
        return false;
    }
    if (iterator->second.revoked) {
        entry = nullptr;
        error = ErrorCode::RevokedKey;
        return false;
    }
    entry = &iterator->second;
    error = ErrorCode::Ok;
    return true;
}

CcNonce RplSecurityEngine::nextNonce() {
    if (nonceGenerator_) {
        return nonceGenerator_();
    }
    static thread_local std::mt19937_64 generator(
        std::random_device{}());
    CcNonce nonce{};
    for (std::uint8_t& byte : nonce) {
        byte = static_cast<std::uint8_t>(generator() & 0xFFU);
    }
    return nonce;
}

bool RplSecurityEngine::ReplayWindow::checkAndAdvance(
    std::uint32_t counter) {
    if (!initialized) {
        initialized = true;
        highest = counter;
        seen = 1U;
        return true;
    }
    if (counter > highest) {
        const std::uint32_t distance = counter - highest;
        if (distance >= 64U) {
            seen = 0U;
        } else {
            seen <<= distance;
        }
        seen |= 1U;
        highest = counter;
        return true;
    }
    const std::uint32_t distance = highest - counter;
    if (distance >= 64U) {
        return false;
    }
    const std::uint64_t bit = std::uint64_t{1} << distance;
    if ((seen & bit) != 0U) {
        return false;
    }
    seen |= bit;
    return true;
}

void RplSecurityEngine::ReplayWindow::reset(std::uint32_t counter) {
    initialized = true;
    highest = counter;
    seen = 1U;
}

std::uint32_t RplSecurityEngine::highestAuthenticatedCounter(
    const SourceId& source, std::uint8_t keyIndex) const {
    const KeyId id{source, keyIndex};
    auto iterator = replay_.find(id);
    if (iterator == replay_.end() || !iterator->second.initialized) {
        return 0U;
    }
    return iterator->second.highest;
}

} // namespace rplsec
