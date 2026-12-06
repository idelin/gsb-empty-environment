#include "av2/station.hpp"

#include "av2/derivation.hpp"

#include <cstring>

namespace av2 {
namespace {

enum class CounterOrder {
    Newer,
    Equal,
    Older,
};

CounterOrder classifyCounter(std::uint16_t candidate,
                             std::uint16_t previous) noexcept {
    if (candidate == previous) {
        return CounterOrder::Equal;
    }
    const std::uint16_t distance =
        static_cast<std::uint16_t>(candidate - previous);
    return distance < 0x8000U ? CounterOrder::Newer : CounterOrder::Older;
}

bool nonceEqual(std::uint32_t left, std::uint32_t right) noexcept {
    return constantTimeEqual(reinterpret_cast<const std::uint8_t*>(&left),
                             reinterpret_cast<const std::uint8_t*>(&right),
                             sizeof(left));
}

}  // namespace

StationSecurity::StationSecurity(const StationConfig& config)
    : nid_(maskNid(config.nid)),
      ccoTei_(config.ccoTei),
      nonceSource_(config.nonceSource),
      plane_(nid_) {}

StationSecurity::~StationSecurity() {
    clearPendingSetKey();
}

std::uint32_t StationSecurity::nextChallengeNonce() {
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        const std::uint32_t candidate =
            nonceSource_ ? nonceSource_() : secureRandomNonce();
        if (candidate == 0) {
            continue;
        }
        if (challengeHistory_.seen(candidate)) {
            continue;
        }
        challengeHistory_.remember(candidate);
        return candidate;
    }
    std::uint32_t candidate = secureRandomNonce();
    while (candidate == 0 || challengeHistory_.seen(candidate)) {
        candidate = secureRandomNonce();
    }
    challengeHistory_.remember(candidate);
    return candidate;
}

std::uint32_t StationSecurity::issueChallenge() {
    challengeNonce_ = nextChallengeNonce();
    challengePending_ = true;
    return challengeNonce_;
}

SetKeyStatus StationSecurity::handleSetKeyRequest(
    const Bytes& message,
    std::uint16_t sourceCcoTei,
    Bytes& confirmMessage) {
    SetKeyRequest request;
    SetKeyStatus status = decodeSetKeyRequest(message, request);
    if (status != SetKeyStatus::Ok) {
        return status;
    }

    if (sourceCcoTei != ccoTei_) {
        return SetKeyStatus::UnauthenticatedCco;
    }
    if (!nidEqual(request.nid, nid_)) {
        return SetKeyStatus::WrongNid;
    }
    if (!challengePending_) {
        return SetKeyStatus::NoPendingChallenge;
    }
    if (!nonceEqual(request.yourNonce, challengeNonce_)) {
        return SetKeyStatus::NonceMismatch;
    }

    challengePending_ = false;
    challengeNonce_ = 0;

    if (request.myNonce == 0 || ccoNonceHistory_.seen(request.myNonce)) {
        return SetKeyStatus::ReplayNonce;
    }

    if (!havePrn_) {
        if (request.prn == 0) {
            return SetKeyStatus::ReplayPrn;
        }
    } else if (classifyCounter(request.prn, lastPrn_) !=
               CounterOrder::Newer) {
        return SetKeyStatus::ReplayPrn;
    }
    if (!havePmn_) {
        if (request.pmn == 0) {
            return SetKeyStatus::ReplayPmn;
        }
    } else if (classifyCounter(request.pmn, lastPmn_) !=
               CounterOrder::Newer) {
        return SetKeyStatus::ReplayPmn;
    }

    if (!isValidKeyType(request.keyType)) {
        return SetKeyStatus::InvalidKeyType;
    }
    if (!isValidSecureEks(request.newEks)) {
        return SetKeyStatus::InvalidEks;
    }
    if (isZeroKey(request.newKey)) {
        return SetKeyStatus::InvalidKey;
    }

    PendingSetKey staged;
    staged.active = true;
    staged.keyType = request.keyType;
    staged.eks = request.newEks;

    if (request.keyType == static_cast<std::uint8_t>(KeyType::Nmk)) {
        const Nid derivedNid = deriveNidFromNmk(request.newKey);
        if (!nidEqual(derivedNid, nid_)) {
            return SetKeyStatus::WrongNid;
        }
        staged.temporaryNmk = request.newKey;
        staged.targetKey = deriveNek(request.newKey, nid_, request.newEks);
    } else {
        staged.targetKey = request.newKey;
    }
    if (isZeroKey(staged.targetKey)) {
        return SetKeyStatus::InvalidKey;
    }

    clearPendingSetKey();
    pending_ = staged;
    secureZero(staged.targetKey.data(), staged.targetKey.size());
    secureZero(staged.temporaryNmk.data(), staged.temporaryNmk.size());

    ccoNonceHistory_.remember(request.myNonce);
    lastPrn_ = request.prn;
    lastPmn_ = request.pmn;
    havePrn_ = true;
    havePmn_ = true;

    SetKeyConfirm confirm;
    confirm.mmv = kMmvAv2;
    confirm.keyType = request.keyType;
    confirm.myNonce = request.yourNonce;
    confirm.yourNonce = request.myNonce;
    confirm.prn = request.prn;
    confirm.pmn = request.pmn;
    confirm.nid = nid_;
    confirm.newEks = request.newEks;
    confirm.result = 0;
    confirmMessage = encodeSetKeyConfirm(confirm);
    return SetKeyStatus::Ok;
}

SetKeyStatus StationSecurity::confirmSetKey() {
    if (!pending_.active) {
        return SetKeyStatus::NoPendingRequest;
    }
    if (!plane_.installKey(pending_.eks, pending_.targetKey)) {
        return SetKeyStatus::InvalidKey;
    }
    clearPendingSetKey();
    return SetKeyStatus::Ok;
}

void StationSecurity::abortPendingSetKey() {
    clearPendingSetKey();
}

bool StationSecurity::hasPendingSetKey() const noexcept {
    return pending_.active;
}

bool StationSecurity::hasTemporaryNmk() const noexcept {
    return pending_.active &&
           pending_.keyType == static_cast<std::uint8_t>(KeyType::Nmk) &&
           !isZeroKey(pending_.temporaryNmk);
}

void StationSecurity::clearPendingSetKey() noexcept {
    secureZero(pending_.targetKey.data(), pending_.targetKey.size());
    secureZero(pending_.temporaryNmk.data(), pending_.temporaryNmk.size());
    pending_ = PendingSetKey{};
}

FrameResult StationSecurity::openFrame(std::uint16_t staTei,
                                       const Bytes& frame,
                                       Bytes& plaintext) {
    return plane_.openFrame(staTei, frame, plaintext);
}

bool StationSecurity::sealFrame(std::uint16_t staTei,
                                std::uint8_t eks,
                                std::uint32_t pks,
                                const Bytes& plaintext,
                                const Iv& iv,
                                Bytes& frame) const {
    return plane_.sealFrame(staTei, eks, pks, plaintext, iv, frame);
}

bool StationSecurity::allocateTxPks(std::uint16_t staTei,
                                     std::uint8_t eks,
                                     std::uint32_t& pks) noexcept {
    return plane_.allocateTxPks(staTei, eks, pks);
}

bool StationSecurity::slotLoaded(std::uint8_t eks) const noexcept {
    return plane_.slotLoaded(eks);
}

bool StationSecurity::isSlotZeroized(std::uint8_t eks) const noexcept {
    return plane_.isSlotZeroized(eks);
}

bool StationSecurity::secureMode() const noexcept {
    return plane_.secureMode();
}

std::uint8_t StationSecurity::activeEks() const noexcept {
    return plane_.activeEks();
}

const Nid& StationSecurity::nid() const noexcept {
    return nid_;
}

FramePlane& StationSecurity::framePlane() noexcept {
    return plane_;
}

const FramePlane& StationSecurity::framePlane() const noexcept {
    return plane_;
}

}  // namespace av2
