#include "av2/cco.hpp"

#include "av2/derivation.hpp"

#include <cstring>

namespace av2 {

CcoSecurity::CcoSecurity(const CcoConfig& config)
    : nid_(maskNid(config.nid)),
      nmk_(config.nmk),
      ccoTei_(config.ccoTei),
      nonceSource_(config.nonceSource),
      plane_(nid_) {}

CcoSecurity::~CcoSecurity() {
    for (auto& entry : pending_) {
        secureZero(entry.second.targetKey.data(),
                   entry.second.targetKey.size());
        secureZero(entry.second.temporaryNmk.data(),
                   entry.second.temporaryNmk.size());
    }
    pending_.clear();
    secureZero(nmk_.data(), nmk_.size());
}

std::uint32_t CcoSecurity::nextNonce() {
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        const std::uint32_t candidate =
            nonceSource_ ? nonceSource_() : secureRandomNonce();
        if (candidate == 0) {
            continue;
        }
        if (nonceHistory_.seen(candidate)) {
            continue;
        }
        nonceHistory_.remember(candidate);
        return candidate;
    }
    std::uint32_t candidate = secureRandomNonce();
    while (candidate == 0 || nonceHistory_.seen(candidate)) {
        candidate = secureRandomNonce();
    }
    nonceHistory_.remember(candidate);
    return candidate;
}

void CcoSecurity::nextRequestCounters(std::uint16_t& prn,
                                      std::uint16_t& pmn) noexcept {
    ++prnCounter_;
    if (prnCounter_ == 0) {
        prnCounter_ = 1;
    }
    ++pmnCounter_;
    if (pmnCounter_ == 0) {
        pmnCounter_ = 1;
    }
    prn = prnCounter_;
    pmn = pmnCounter_;
}

SetKeyStatus CcoSecurity::beginSetKeyRequest(
    std::uint16_t staTei,
    std::uint32_t staChallenge,
    KeyType keyType,
    std::uint8_t newEks,
    Bytes& requestMessage,
    const Key128* suppliedKey) {
    if (staChallenge == 0) {
        return SetKeyStatus::NonceMismatch;
    }
    if (!isValidKeyType(static_cast<std::uint8_t>(keyType))) {
        return SetKeyStatus::InvalidKeyType;
    }
    if (!isValidSecureEks(newEks)) {
        return SetKeyStatus::InvalidEks;
    }

    PendingSetKey staged;
    staged.active = true;
    staged.staNonce = staChallenge;
    staged.keyType = static_cast<std::uint8_t>(keyType);
    staged.eks = newEks;

    Key128 material{};
    if (keyType == KeyType::Nmk) {
        if (suppliedKey != nullptr) {
            material = *suppliedKey;
        } else {
            material = nmk_;
        }
        if (isZeroKey(material)) {
            return SetKeyStatus::InvalidKey;
        }
        if (!nidEqual(deriveNidFromNmk(material), nid_)) {
            secureZero(material.data(), material.size());
            return SetKeyStatus::WrongNid;
        }
        staged.temporaryNmk = material;
        staged.targetKey = deriveNek(material, nid_, newEks);
    } else {
        if (suppliedKey == nullptr || isZeroKey(*suppliedKey)) {
            return SetKeyStatus::InvalidKey;
        }
        material = *suppliedKey;
        staged.targetKey = *suppliedKey;
    }
    secureZero(material.data(), material.size());
    if (isZeroKey(staged.targetKey)) {
        return SetKeyStatus::InvalidKey;
    }

    staged.ccoNonce = nextNonce();
    nextRequestCounters(staged.prn, staged.pmn);

    clearPending(staTei);
    pending_[staTei] = staged;
    secureZero(staged.targetKey.data(), staged.targetKey.size());
    secureZero(staged.temporaryNmk.data(), staged.temporaryNmk.size());

    SetKeyRequest request;
    request.mmv = kMmvAv2;
    request.keyType = static_cast<std::uint8_t>(keyType);
    request.myNonce = pending_[staTei].ccoNonce;
    request.yourNonce = pending_[staTei].staNonce;
    request.prn = pending_[staTei].prn;
    request.pmn = pending_[staTei].pmn;
    request.nid = nid_;
    request.newEks = newEks;
    request.newKey =
        keyType == KeyType::Nmk ? pending_[staTei].temporaryNmk
                                : pending_[staTei].targetKey;
    requestMessage = encodeSetKeyRequest(request);
    secureZero(request.newKey.data(), request.newKey.size());
    return SetKeyStatus::Ok;
}

SetKeyStatus CcoSecurity::handleSetKeyConfirm(
    std::uint16_t sourceStaTei,
    const Bytes& message) {
    SetKeyConfirm confirm;
    SetKeyStatus status = decodeSetKeyConfirm(message, confirm);
    if (status != SetKeyStatus::Ok) {
        return status;
    }

    auto found = pending_.find(sourceStaTei);
    if (found == pending_.end() || !found->second.active) {
        return SetKeyStatus::NoPendingRequest;
    }
    const PendingSetKey& pending = found->second;

    if (!nidEqual(confirm.nid, nid_)) {
        return SetKeyStatus::WrongNid;
    }
    if (confirm.result != 0) {
        return SetKeyStatus::ResponseMismatch;
    }
    if (confirm.myNonce != pending.staNonce ||
        confirm.yourNonce != pending.ccoNonce) {
        return SetKeyStatus::NonceMismatch;
    }
    if (confirm.prn != pending.prn || confirm.pmn != pending.pmn ||
        confirm.keyType != pending.keyType ||
        confirm.newEks != pending.eks) {
        return SetKeyStatus::ResponseMismatch;
    }

    if (!plane_.installKey(pending.eks, pending.targetKey)) {
        return SetKeyStatus::InvalidKey;
    }
    clearPending(sourceStaTei);
    return SetKeyStatus::Ok;
}

void CcoSecurity::abortPendingSetKey(std::uint16_t staTei) {
    clearPending(staTei);
}

bool CcoSecurity::hasPendingSetKey(std::uint16_t staTei) const noexcept {
    const auto found = pending_.find(staTei);
    return found != pending_.end() && found->second.active;
}

bool CcoSecurity::hasTemporaryNmk(std::uint16_t staTei) const noexcept {
    const auto found = pending_.find(staTei);
    return found != pending_.end() && found->second.active &&
           found->second.keyType == static_cast<std::uint8_t>(KeyType::Nmk) &&
           !isZeroKey(found->second.temporaryNmk);
}

void CcoSecurity::clearPending(std::uint16_t staTei) noexcept {
    auto found = pending_.find(staTei);
    if (found == pending_.end()) {
        return;
    }
    secureZero(found->second.targetKey.data(),
               found->second.targetKey.size());
    secureZero(found->second.temporaryNmk.data(),
               found->second.temporaryNmk.size());
    pending_.erase(found);
}

FrameResult CcoSecurity::openFrame(std::uint16_t staTei,
                                   const Bytes& frame,
                                   Bytes& plaintext) {
    return plane_.openFrame(staTei, frame, plaintext);
}

bool CcoSecurity::sealFrame(std::uint16_t staTei,
                            std::uint8_t eks,
                            std::uint32_t pks,
                            const Bytes& plaintext,
                            const Iv& iv,
                            Bytes& frame) const {
    return plane_.sealFrame(staTei, eks, pks, plaintext, iv, frame);
}

bool CcoSecurity::allocateTxPks(std::uint16_t staTei,
                                std::uint8_t eks,
                                std::uint32_t& pks) noexcept {
    return plane_.allocateTxPks(staTei, eks, pks);
}

bool CcoSecurity::slotLoaded(std::uint8_t eks) const noexcept {
    return plane_.slotLoaded(eks);
}

bool CcoSecurity::isSlotZeroized(std::uint8_t eks) const noexcept {
    return plane_.isSlotZeroized(eks);
}

bool CcoSecurity::secureMode() const noexcept {
    return plane_.secureMode();
}

std::uint8_t CcoSecurity::activeEks() const noexcept {
    return plane_.activeEks();
}

std::uint16_t CcoSecurity::ccoTei() const noexcept {
    return ccoTei_;
}

const Nid& CcoSecurity::nid() const noexcept {
    return nid_;
}

FramePlane& CcoSecurity::framePlane() noexcept {
    return plane_;
}

const FramePlane& CcoSecurity::framePlane() const noexcept {
    return plane_;
}

}  // namespace av2
