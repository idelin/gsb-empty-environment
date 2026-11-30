#include "tpm2nv/tpm2nv.hpp"

#include <cstring>

namespace tpm2nv {

namespace {

constexpr std::uint32_t kFirstSessionHandle = 0x02000000u;
constexpr std::uint8_t kSessionAttrContinue = 0x01u;

void copyBytes(std::uint8_t* destination, const std::uint8_t* source,
               std::size_t length) {
    if (length > 0u) {
        std::memcpy(destination, source, length);
    }
}

void putBigEndianU32(std::uint8_t* target, std::uint32_t value) {
    target[0] = static_cast<std::uint8_t>((value >> 24) & 0xffu);
    target[1] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
    target[2] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    target[3] = static_cast<std::uint8_t>(value & 0xffu);
}

std::uint32_t maskBitCount(std::uint32_t mask) {
    std::uint32_t count = 0u;
    std::uint32_t remaining = mask;
    while (remaining != 0u) {
        remaining &= (remaining - 1u);
        ++count;
    }
    return count;
}

} // namespace

Tpm2Nv::Tpm2Nv(DaConfig daConfig)
    : rngState_(0x243f6a8885a308d3u),
      clockMs_(0u),
      daConfig_(daConfig),
      failedAuths_(0u),
      lockoutUntilMs_(0u),
      lockoutActive_(false),
      nextSessionHandle_(kFirstSessionHandle) {}

void Tpm2Nv::seedRng(std::uint64_t seed) {
    rngState_ = seed == 0u ? 0x9e3779b97f4a7c15u : seed;
}

std::uint64_t Tpm2Nv::nextRandom() {
    // splitmix64: deterministic, dependency-free PRNG for nonce generation.
    std::uint64_t z = (rngState_ += 0x9e3779b97f4a7c15u);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
    return z ^ (z >> 31);
}

Nonce Tpm2Nv::mintNonce() {
    Nonce nonce{};
    for (std::size_t i = 0u; i < kNonceSize; i += 8u) {
        const std::uint64_t randomWord = nextRandom();
        for (std::size_t byte = 0u; byte < 8u; ++byte) {
            const unsigned int shift =
                static_cast<unsigned int>((7u - byte) * 8u);
            nonce[i + byte] =
                static_cast<std::uint8_t>((randomWord >> shift) & 0xffu);
        }
    }
    return nonce;
}

void Tpm2Nv::advanceTime(std::uint64_t milliseconds) {
    clockMs_ += milliseconds;
    evaluateLockout();
}

std::uint64_t Tpm2Nv::nowMs() const {
    return clockMs_;
}

bool Tpm2Nv::inLockout() const {
    return lockoutActive_;
}

std::uint32_t Tpm2Nv::failedAuthCount() const {
    return failedAuths_;
}

void Tpm2Nv::platformClearLockout() {
    failedAuths_ = 0u;
    lockoutActive_ = false;
    lockoutUntilMs_ = 0u;
}

void Tpm2Nv::evaluateLockout() {
    if (lockoutActive_ && clockMs_ >= lockoutUntilMs_) {
        lockoutActive_ = false;
        failedAuths_ = 0u;
        lockoutUntilMs_ = 0u;
    }
}

TpmRc Tpm2Nv::pcrExtend(std::uint32_t pcrIndex, const std::uint8_t* data,
                        std::size_t length) {
    if (pcrIndex >= TPM2NV_PCR_COUNT || data == nullptr) {
        return TpmRc::kBadParam;
    }
    Sha256 engine;
    engine.putBytes(pcrs_[pcrIndex].data(), pcrs_[pcrIndex].size());
    engine.putBytes(data, length);
    pcrs_[pcrIndex] = engine.finish();
    return TpmRc::kSuccess;
}

TpmRc Tpm2Nv::pcrReset(std::uint32_t pcrIndex) {
    if (pcrIndex >= TPM2NV_PCR_COUNT) {
        return TpmRc::kBadParam;
    }
    pcrs_[pcrIndex].fill(0u);
    return TpmRc::kSuccess;
}

Digest Tpm2Nv::pcrRead(std::uint32_t pcrIndex) const {
    if (pcrIndex >= TPM2NV_PCR_COUNT) {
        return Digest{};
    }
    return pcrs_[pcrIndex];
}

Tpm2Nv::NvSlot* Tpm2Nv::findNv(std::uint32_t handle) {
    for (std::size_t i = 0u; i < TPM2NV_MAX_NV_INDEXES; ++i) {
        if (nvSlots_[i].image.defined &&
            nvSlots_[i].image.handle == handle) {
            return &nvSlots_[i];
        }
    }
    return nullptr;
}

const Tpm2Nv::NvSlot* Tpm2Nv::findNv(std::uint32_t handle) const {
    for (std::size_t i = 0u; i < TPM2NV_MAX_NV_INDEXES; ++i) {
        if (nvSlots_[i].image.defined &&
            nvSlots_[i].image.handle == handle) {
            return &nvSlots_[i];
        }
    }
    return nullptr;
}

Tpm2Nv::SessionSlot* Tpm2Nv::findSession(std::uint32_t handle) {
    for (std::size_t i = 0u; i < TPM2NV_MAX_SESSIONS; ++i) {
        if (sessions_[i].inUse &&
            sessions_[i].credential.handle == handle) {
            return &sessions_[i];
        }
    }
    return nullptr;
}

const Tpm2Nv::SessionSlot*
Tpm2Nv::findSession(std::uint32_t handle) const {
    for (std::size_t i = 0u; i < TPM2NV_MAX_SESSIONS; ++i) {
        if (sessions_[i].inUse &&
            sessions_[i].credential.handle == handle) {
            return &sessions_[i];
        }
    }
    return nullptr;
}

TpmRc Tpm2Nv::nvDefine(std::uint32_t handle, std::uint32_t attributes,
                       const Digest& authPolicy, std::uint16_t dataSize) {
    if (handle == 0u) {
        return TpmRc::kBadParam;
    }
    if (findNv(handle) != nullptr) {
        return TpmRc::kNvDefined;
    }
    const bool isCounter = (attributes & kNvCounter) != 0u;
    const std::uint16_t effectiveSize =
        isCounter ? static_cast<std::uint16_t>(kCounterDataSize) : dataSize;
    if (effectiveSize == 0u ||
        effectiveSize > TPM2NV_MAX_NV_DATA) {
        return TpmRc::kAttributes;
    }
    if (isCounter &&
        (attributes & (kNvAuthWrite | kNvPolicyWrite)) == 0u) {
        return TpmRc::kAttributes;
    }
    if ((attributes & (kNvAuthWrite | kNvPolicyWrite)) ==
        (kNvAuthWrite | kNvPolicyWrite)) {
        return TpmRc::kAttributes;
    }
    NvSlot* target = nullptr;
    for (std::size_t i = 0u; i < TPM2NV_MAX_NV_INDEXES; ++i) {
        if (!nvSlots_[i].image.defined) {
            target = &nvSlots_[i];
            break;
        }
    }
    if (target == nullptr) {
        return TpmRc::kNoSpace;
    }

    target->image = NvImage{};
    target->image.handle = handle;
    target->image.attributes = attributes;
    target->image.authPolicy = authPolicy;
    target->image.dataSize = effectiveSize;
    target->image.defined = true;
    target->image.written = false;
    target->image.committed = true;
    target->image.counterValue = 0u;
    target->image.committedCounterValue = 0u;
    return TpmRc::kSuccess;
}

TpmRc Tpm2Nv::nvUndefine(std::uint32_t handle) {
    NvSlot* target = findNv(handle);
    if (target == nullptr) {
        return TpmRc::kHandle;
    }
    target->image = NvImage{};
    return TpmRc::kSuccess;
}

bool Tpm2Nv::nvExists(std::uint32_t handle) const {
    return findNv(handle) != nullptr;
}

TpmRc Tpm2Nv::nvGetCounter(std::uint32_t handle,
                           std::uint64_t& value) const {
    const NvSlot* target = findNv(handle);
    if (target == nullptr) {
        return TpmRc::kHandle;
    }
    if ((target->image.attributes & kNvCounter) == 0u) {
        return TpmRc::kAttributes;
    }
    value = target->image.counterValue;
    return TpmRc::kSuccess;
}

TpmRc Tpm2Nv::nvReadRaw(std::uint32_t handle, std::uint16_t offset,
                        std::uint8_t* output, std::uint16_t length) const {
    const NvSlot* target = findNv(handle);
    if (target == nullptr) {
        return TpmRc::kHandle;
    }
    if (output == nullptr) {
        return TpmRc::kBadParam;
    }
    const NvImage& image = target->image;
    if ((image.attributes & (kNvAuthRead | kNvPolicyRead)) != 0u) {
        return TpmRc::kNvAuthorization;
    }
    if ((image.attributes & kNvReadLocked) != 0u) {
        return TpmRc::kNvLockout;
    }
    const std::uint32_t end =
        static_cast<std::uint32_t>(offset) +
        static_cast<std::uint32_t>(length);
    if (end > static_cast<std::uint32_t>(image.dataSize)) {
        return TpmRc::kNvRange;
    }
    copyBytes(output, image.data.data() + offset, length);
    return TpmRc::kSuccess;
}

Digest Tpm2Nv::deriveSessionKey(const Nonce& nonceCaller,
                                const Nonce& nonceTpm) const {
    // Deterministic KDF stand-in for TPM2_StartAuthSession: model and host
    // helper derive the same HMAC key from the exchanged nonces.
    static const std::uint8_t label[] = {'K', 'D', 'F', 'A', 0x00};
    Sha256 engine;
    engine.putBytes(label, sizeof(label));
    engine.putBytes(nonceCaller.data(), nonceCaller.size());
    engine.putBytes(nonceTpm.data(), nonceTpm.size());
    return engine.finish();
}

SessionCredential Tpm2Nv::startAuthSession(SessionType type,
                                           const Nonce& nonceCaller,
                                           bool trial) {
    SessionCredential credential{};
    if (trial && type != SessionType::kPolicy) {
        return credential;
    }
    SessionSlot* slot = nullptr;
    for (std::size_t i = 0u; i < TPM2NV_MAX_SESSIONS; ++i) {
        if (!sessions_[i].inUse) {
            slot = &sessions_[i];
            break;
        }
    }
    if (slot == nullptr) {
        return credential;
    }

    slot->inUse = true;
    slot->consumed = false;
    slot->nonceHistoryCount = 0u;
    slot->pcrBound = false;
    slot->policyDigest.fill(0u);
    slot->pcrMask = 0u;
    slot->credential.handle = nextSessionHandle_;
    slot->credential.type = type;
    slot->credential.trial = trial;
    slot->credential.nonceTpm = mintNonce();
    slot->credential.sessionKey =
        deriveSessionKey(nonceCaller, slot->credential.nonceTpm);
    ++nextSessionHandle_;
    credential = slot->credential;
    return credential;
}

TpmRc Tpm2Nv::flushSession(std::uint32_t sessionHandle) {
    SessionSlot* slot = findSession(sessionHandle);
    if (slot == nullptr) {
        return TpmRc::kNoSession;
    }
    *slot = SessionSlot{};
    return TpmRc::kSuccess;
}

TpmRc Tpm2Nv::getSessionView(std::uint32_t sessionHandle,
                             SessionView& view) const {
    const SessionSlot* slot = findSession(sessionHandle);
    if (slot == nullptr) {
        return TpmRc::kNoSession;
    }
    view.handle = slot->credential.handle;
    view.type = slot->credential.type;
    view.trial = slot->credential.trial;
    view.valid = slot->inUse;
    view.consumed = slot->consumed;
    view.policyDigest = slot->policyDigest;
    view.pcrBound = slot->pcrBound;
    view.nonceTpm = slot->credential.nonceTpm;
    view.hasLastCaller = slot->nonceHistoryCount > 0u;
    if (view.hasLastCaller) {
        view.lastNonceCaller =
            slot->callerNonceHistory[slot->nonceHistoryCount - 1u];
    }
    return TpmRc::kSuccess;
}

Digest Tpm2Nv::extendDigest(const Digest& current, std::uint32_t commandCode,
                            const Digest& cpHash) {
    // TPM 2.0 Part 1, Section 23.2.4:
    // policyDigest_new = H(policyDigest_old || cc || cpHashA).
    Sha256 engine;
    engine.putBytes(current.data(), current.size());
    engine.putU32(commandCode);
    engine.putBytes(cpHash.data(), cpHash.size());
    return engine.finish();
}

Digest Tpm2Nv::computePolicyPcrHash(std::uint32_t pcrMask) const {
    // Canonical cpHash for TPM2_PolicyPCR:
    // H(pcrDigest || selectionCount || { hashAlg || pcrSelectSize || select }).
    Sha256 pcrComposite;
    for (std::uint32_t i = 0u; i < TPM2NV_PCR_COUNT; ++i) {
        if ((pcrMask & (1u << i)) != 0u) {
            pcrComposite.putU32(i);
            pcrComposite.putBytes(pcrs_[i].data(), pcrs_[i].size());
        }
    }
    const Digest pcrDigest = pcrComposite.finish();

    const std::uint32_t selected = maskBitCount(pcrMask);
    const std::uint8_t selectBytes =
        static_cast<std::uint8_t>((TPM2NV_PCR_COUNT + 7u) / 8u);
    Sha256 cpHash;
    cpHash.putBytes(pcrDigest.data(), pcrDigest.size());
    cpHash.putU32(1u);
    cpHash.putU16(static_cast<std::uint16_t>(kDigestSize));
    cpHash.putU16(static_cast<std::uint16_t>(selectBytes));
    for (std::uint8_t byteIndex = 0u;
         byteIndex < selectBytes; ++byteIndex) {
        std::uint8_t selectByte = 0u;
        for (std::uint8_t bit = 0u; bit < 8u; ++bit) {
            const std::uint32_t pcr =
                static_cast<std::uint32_t>(byteIndex) * 8u +
                static_cast<std::uint32_t>(bit);
            if (pcr < TPM2NV_PCR_COUNT &&
                (pcrMask & (1u << pcr)) != 0u) {
                selectByte =
                    static_cast<std::uint8_t>(selectByte | (1u << bit));
            }
        }
        cpHash.putBytes(&selectByte, 1u);
    }
    (void)selected;
    return cpHash.finish();
}

TpmRc Tpm2Nv::policyPcr(std::uint32_t sessionHandle, std::uint32_t pcrMask) {
    SessionSlot* slot = findSession(sessionHandle);
    if (slot == nullptr) {
        return TpmRc::kNoSession;
    }
    if (slot->credential.type != SessionType::kPolicy) {
        return TpmRc::kSessionPolicy;
    }
    if (pcrMask == 0u) {
        return TpmRc::kBadParam;
    }
    if (pcrMask >= (1u << TPM2NV_PCR_COUNT)) {
        return TpmRc::kBadParam;
    }
    const Digest cpHash = computePolicyPcrHash(pcrMask);
    slot->policyDigest =
        extendDigest(slot->policyDigest, kCcPolicyPcr, cpHash);
    // The recorded cpHash commits to the PCR values at policy time; any
    // later PCR extend changes the bank and invalidates this binding.
    slot->pcrBound = !slot->credential.trial;
    slot->pcrMask = pcrMask;
    if (slot->pcrBound) {
        for (std::uint32_t i = 0u; i < TPM2NV_PCR_COUNT; ++i) {
            slot->pcrSnapshot[i] = pcrs_[i];
        }
    }
    return TpmRc::kSuccess;
}

Digest Tpm2Nv::computeNvName(std::uint32_t handle) const {
    // TPM name for an NV index: H(TPM_HANDLE_NV || nvPublic).
    const NvSlot* target = findNv(handle);
    if (target == nullptr) {
        return Digest{};
    }
    Sha256 engine;
    engine.putU32(handle);
    engine.putU32(target->image.attributes);
    engine.putU16(target->image.dataSize);
    engine.putBytes(target->image.authPolicy.data(), kDigestSize);
    return engine.finish();
}

Digest Tpm2Nv::computePolicyNvHash(std::uint32_t nvHandle,
                                   const std::uint8_t* operandB,
                                   std::uint16_t operandSize,
                                   std::uint16_t offset,
                                   std::uint16_t eqOp) const {
    // Canonical cpHash for TPM2_PolicyNV:
    // H(nvIndexName || offset || operandSize || operandB || operation).
    const Digest nvName = computeNvName(nvHandle);
    Sha256 engine;
    engine.putBytes(nvName.data(), nvName.size());
    engine.putU16(offset);
    engine.putU16(operandSize);
    if (operandSize > 0u && operandB != nullptr) {
        engine.putBytes(operandB, operandSize);
    }
    engine.putU16(eqOp);
    return engine.finish();
}

bool Tpm2Nv::evaluateComparison(const std::uint8_t* operandA,
                                const std::uint8_t* operandB,
                                std::uint16_t size, std::uint16_t eqOp) {
    bool result = false;
    switch (eqOp) {
        case kEoEq:
            result = constantTimeEquals(operandA, operandB, size);
            break;
        case kEoNeq:
            result = !constantTimeEquals(operandA, operandB, size);
            break;
        case kEoUnsignedGt:
        case kEoUnsignedLt:
        case kEoUnsignedGe:
        case kEoUnsignedLe: {
            int ordering = 0;
            for (std::uint16_t i = 0u; i < size; ++i) {
                if (operandA[i] != operandB[i]) {
                    ordering = operandA[i] > operandB[i] ? 1 : -1;
                    break;
                }
            }
            result = (eqOp == kEoUnsignedGt && ordering > 0) ||
                     (eqOp == kEoUnsignedLt && ordering < 0) ||
                     (eqOp == kEoUnsignedGe && ordering >= 0) ||
                     (eqOp == kEoUnsignedLe && ordering <= 0);
            break;
        }
        case kEoSignedGt:
        case kEoSignedLt:
        case kEoSignedGe:
        case kEoSignedLe: {
            int ordering = 0;
            const bool aNegative = (operandA[0] & 0x80u) != 0u;
            const bool bNegative = (operandB[0] & 0x80u) != 0u;
            if (aNegative != bNegative) {
                ordering = aNegative ? -1 : 1;
            } else {
                for (std::uint16_t i = 0u; i < size; ++i) {
                    if (operandA[i] != operandB[i]) {
                        ordering = operandA[i] > operandB[i] ? 1 : -1;
                        break;
                    }
                }
            }
            result = (eqOp == kEoSignedGt && ordering > 0) ||
                     (eqOp == kEoSignedLt && ordering < 0) ||
                     (eqOp == kEoSignedGe && ordering >= 0) ||
                     (eqOp == kEoSignedLe && ordering <= 0);
            break;
        }
        case kEoBitset:
        case kEoBitclear: {
            bool allBits = true;
            for (std::uint16_t i = 0u; i < size; ++i) {
                const std::uint8_t masked =
                    static_cast<std::uint8_t>(operandA[i] & operandB[i]);
                const bool failed = eqOp == kEoBitset
                                        ? (masked != operandB[i])
                                        : (masked != 0u);
                if (failed) {
                    allBits = false;
                    break;
                }
            }
            result = allBits;
            break;
        }
        default:
            result = false;
            break;
    }
    return result;
}

TpmRc Tpm2Nv::policyNv(std::uint32_t sessionHandle, std::uint32_t nvHandle,
                       const std::uint8_t* operandB, std::uint16_t operandSize,
                       std::uint16_t offset, std::uint16_t eqOp) {
    SessionSlot* slot = findSession(sessionHandle);
    if (slot == nullptr) {
        return TpmRc::kNoSession;
    }
    if (slot->credential.type != SessionType::kPolicy) {
        return TpmRc::kSessionPolicy;
    }
    NvSlot* target = findNv(nvHandle);
    if (target == nullptr) {
        return TpmRc::kHandle;
    }
    const std::uint32_t span =
        static_cast<std::uint32_t>(offset) +
        static_cast<std::uint32_t>(operandSize);
    if (operandSize == 0u ||
        span > static_cast<std::uint32_t>(target->image.dataSize)) {
        return TpmRc::kNvRange;
    }
    if ((operandSize > 1u &&
         (eqOp == kEoBitset || eqOp == kEoBitclear)) ||
        operandSize > 8u) {
        return TpmRc::kBadParam;
    }

    const Digest cpHash = computePolicyNvHash(nvHandle, operandB, operandSize,
                                              offset, eqOp);
    // Trial sessions only compute digests; they cannot evaluate NV state.
    if (!slot->credential.trial) {
        const bool satisfied = evaluateComparison(
            target->image.data.data() + offset, operandB, operandSize, eqOp);
        if (!satisfied) {
            return TpmRc::kPolicy;
        }
    }
    slot->policyDigest =
        extendDigest(slot->policyDigest, kCcPolicyNv, cpHash);
    return TpmRc::kSuccess;
}

TpmRc Tpm2Nv::policyNvU32(std::uint32_t sessionHandle, std::uint32_t nvHandle,
                          std::uint32_t operandB, std::uint16_t offset,
                          std::uint16_t eqOp) {
    std::uint8_t encoded[4];
    putBigEndianU32(encoded, operandB);
    return policyNv(sessionHandle, nvHandle, encoded,
                    static_cast<std::uint16_t>(sizeof(encoded)), offset,
                    eqOp);
}

TpmRc Tpm2Nv::getPolicyDigest(std::uint32_t sessionHandle,
                              Digest& digest) const {
    const SessionSlot* slot = findSession(sessionHandle);
    if (slot == nullptr) {
        return TpmRc::kNoSession;
    }
    digest = slot->policyDigest;
    return TpmRc::kSuccess;
}

Digest Tpm2Nv::cpHashNvIncrement(std::uint32_t nvIndex,
                                  std::uint32_t authHandle) {
    Sha256 engine;
    engine.putU32(kCcNvIncrement);
    engine.putU32(authHandle);
    engine.putU32(nvIndex);
    return engine.finish();
}

Digest Tpm2Nv::cpHashNvWrite(std::uint32_t nvIndex,
                              std::uint32_t authHandle,
                              std::uint16_t offset,
                              const std::uint8_t* data,
                              std::uint16_t length) {
    Sha256 engine;
    engine.putU32(kCcNvWrite);
    engine.putU32(authHandle);
    engine.putU32(nvIndex);
    engine.putU16(offset);
    engine.putU16(length);
    if (length > 0u && data != nullptr) {
        engine.putBytes(data, length);
    }
    return engine.finish();
}

Digest Tpm2Nv::cpHashNvRead(std::uint32_t nvIndex,
                             std::uint32_t authHandle,
                             std::uint16_t offset, std::uint16_t length) {
    Sha256 engine;
    engine.putU32(kCcNvRead);
    engine.putU32(authHandle);
    engine.putU32(nvIndex);
    engine.putU16(offset);
    engine.putU16(length);
    return engine.finish();
}

Digest Tpm2Nv::computeCommandHmac(const SessionCredential& credential,
                                  const Nonce& nonceCaller,
                                  std::uint32_t commandCode,
                                  const Digest& cpHash,
                                  bool continueSession) {
    // TPM 2.0 Part 1, Section 19.6.2 HMAC input:
    // sessionAttributes(1) || nonceCaller || nonceTPM || cpHash || cc.
    std::uint8_t attributes = 0u;
    if (continueSession) {
        attributes |= kSessionAttrContinue;
    }
    Sha256 message;
    message.putBytes(&attributes, 1u);
    message.putBytes(nonceCaller.data(), nonceCaller.size());
    message.putBytes(credential.nonceTpm.data(),
                     credential.nonceTpm.size());
    message.putBytes(cpHash.data(), cpHash.size());
    message.putU32(commandCode);
    const Digest encoded = message.finish();
    return hmacSha256(credential.sessionKey.data(),
                      credential.sessionKey.size(), encoded.data(),
                      encoded.size());
}

TpmRc Tpm2Nv::authorize(const HmacAuthRequest& request, const Digest& hmac,
                        bool isWrite, SessionSlot*& sessionOut,
                        NvSlot*& nvOut) {
    sessionOut = nullptr;
    nvOut = nullptr;
    evaluateLockout();

    NvSlot* target = findNv(request.nvIndex);
    if (target == nullptr) {
        return TpmRc::kHandle;
    }
    const bool noDa = (target->image.attributes & kNvNoDa) != 0u;
    if (lockoutActive_ && !noDa) {
        return TpmRc::kLockedOut;
    }

    SessionSlot* session = findSession(request.sessionHandle);
    if (session == nullptr) {
        return TpmRc::kNoSession;
    }
    // Replay defense: a nonceCaller already seen on this session can never
    // authorize a second command, even after several fresh commands ran.
    for (std::uint8_t i = 0u; i < session->nonceHistoryCount; ++i) {
        if (constantTimeEquals(session->callerNonceHistory[i].data(),
                               request.nonceCaller.data(), kNonceSize)) {
            return TpmRc::kReplay;
        }
    }
    if (session->consumed) {
        return TpmRc::kSessionConsumed;
    }

    const Digest expectedHmac = computeCommandHmac(
        session->credential, request.nonceCaller, request.commandCode,
        request.cpHash, request.continueSession);
    if (!constantTimeEquals(expectedHmac.data(), hmac.data(), kDigestSize)) {
        if (!noDa) {
            ++failedAuths_;
            if (failedAuths_ >= daConfig_.maxFailedAuths) {
                lockoutActive_ = true;
                lockoutUntilMs_ =
                    clockMs_ + daConfig_.lockoutDurationMs;
            }
        }
        return TpmRc::kBadAuth;
    }

    // Fresh, HMAC-bound authorization. Policy sessions must additionally
    // satisfy the complete compound policy before any write is unlocked.
    if (session->credential.type == SessionType::kPolicy) {
        if (session->credential.trial) {
            return TpmRc::kSessionPolicy;
        }
        if (session->pcrBound) {
            bool pcrFresh = true;
            for (std::uint32_t i = 0u; i < TPM2NV_PCR_COUNT; ++i) {
                if ((session->pcrMask & (1u << i)) != 0u &&
                    !constantTimeEquals(session->pcrSnapshot[i].data(),
                                        pcrs_[i].data(), kDigestSize)) {
                    pcrFresh = false;
                    break;
                }
            }
            if (!pcrFresh) {
                // A stale policy can never be repaired on this session.
                session->policyDigest.fill(0u);
                session->pcrBound = false;
                session->pcrMask = 0u;
                return TpmRc::kPolicy;
            }
        }
        if (!constantTimeEquals(session->policyDigest.data(),
                                target->image.authPolicy.data(),
                                kDigestSize)) {
            session->policyDigest.fill(0u);
            session->pcrBound = false;
            session->pcrMask = 0u;
            return TpmRc::kPolicyFail;
        }
        if (isWrite &&
            (target->image.attributes & kNvPolicyWrite) == 0u) {
            return TpmRc::kNvAuthorization;
        }
        if (!isWrite &&
            (target->image.attributes & kNvPolicyRead) == 0u) {
            return TpmRc::kNvAuthorization;
        }
    } else {
        if (isWrite &&
            (target->image.attributes & kNvAuthWrite) == 0u) {
            return TpmRc::kNvAuthorization;
        }
        if (!isWrite &&
            (target->image.attributes & kNvAuthRead) == 0u) {
            return TpmRc::kNvAuthorization;
        }
    }

    if (isWrite &&
        (target->image.attributes & kNvWriteLocked) != 0u) {
        return TpmRc::kNvLockout;
    }

    failedAuths_ = 0u;
    sessionOut = session;
    nvOut = target;
    return TpmRc::kSuccess;
}

void Tpm2Nv::recordCallerNonce(SessionSlot* session, const Nonce& nonce) {
    constexpr std::size_t kHistoryCapacity =
        sizeof(session->callerNonceHistory) / sizeof(session->callerNonceHistory[0]);
    if (session->nonceHistoryCount < kHistoryCapacity) {
        session->callerNonceHistory[session->nonceHistoryCount] = nonce;
        ++session->nonceHistoryCount;
    } else {
        // Defensive overwrite: with bounded embedded sessions this path is
        // unreachable, but it keeps the newest nonce recorded.
        session->callerNonceHistory[kHistoryCapacity - 1u] = nonce;
    }
}

TpmRc Tpm2Nv::nvIncrementAuthorized(const HmacAuthRequest& request,
                                    const Digest& hmac) {
    SessionSlot* session = nullptr;
    NvSlot* target = nullptr;
    TpmRc rc = authorize(request, hmac, true, session, target);
    if (rc != TpmRc::kSuccess || session == nullptr || target == nullptr) {
        return rc;
    }
    if ((target->image.attributes & kNvCounter) == 0u) {
        return TpmRc::kAttributes;
    }
    if (request.commandCode != kCcNvIncrement) {
        return TpmRc::kPolicyCcp;
    }
    const Digest expectedCp =
        cpHashNvIncrement(target->image.handle,
                          target->image.handle);
    if (!constantTimeEquals(expectedCp.data(), request.cpHash.data(),
                            kDigestSize)) {
        return TpmRc::kPolicyCcp;
    }

    if (target->image.counterValue == UINT64_MAX) {
        return TpmRc::kNvRange;
    }
    ++target->image.counterValue;
    target->image.written = true;
    target->image.committed =
        (target->image.attributes & kNvOrderly) == 0u;
    std::uint8_t encoded[8];
    for (std::size_t i = 0u; i < 8u; ++i) {
        const unsigned int shift =
            static_cast<unsigned int>((7u - i) * 8u);
        encoded[i] = static_cast<std::uint8_t>(
            (target->image.counterValue >> shift) & 0xffu);
    }
    copyBytes(target->image.data.data(), encoded, sizeof(encoded));

    // Single-use authorization: bind caller nonce, rotate TPM nonce and
    // retire the session so any replayed blob fails authorization.
    recordCallerNonce(session, request.nonceCaller);
    // Retained sessions stay live but keep the spent nonce on record, so
    // replay is refused at the next authorize() entry.
    session->consumed = !request.continueSession;
    if (request.continueSession &&
        session->credential.type == SessionType::kPolicy) {
        session->policyDigest.fill(0u);
        session->pcrBound = false;
        session->pcrMask = 0u;
    }
    session->credential.nonceTpm = mintNonce();
    if (!request.continueSession) {
        flushSession(session->credential.handle);
    }
    return TpmRc::kSuccess;
}

TpmRc Tpm2Nv::nvWriteAuthorized(const HmacAuthRequest& request,
                                const Digest& hmac, std::uint16_t offset,
                                const std::uint8_t* data,
                                std::uint16_t length) {
    SessionSlot* session = nullptr;
    NvSlot* target = nullptr;
    TpmRc rc = authorize(request, hmac, true, session, target);
    if (rc != TpmRc::kSuccess || session == nullptr || target == nullptr) {
        return rc;
    }
    if ((target->image.attributes & kNvCounter) != 0u) {
        // Counters may only move through NV_Increment, never raw writes.
        return TpmRc::kAttributes;
    }
    if (request.commandCode != kCcNvWrite) {
        return TpmRc::kPolicyCcp;
    }
    const std::uint32_t span =
        static_cast<std::uint32_t>(offset) +
        static_cast<std::uint32_t>(length);
    if (data == nullptr ||
        span > static_cast<std::uint32_t>(target->image.dataSize)) {
        return TpmRc::kNvRange;
    }
    const Digest expectedCp =
        cpHashNvWrite(target->image.handle, target->image.handle, offset,
                      data, length);
    if (!constantTimeEquals(expectedCp.data(), request.cpHash.data(),
                            kDigestSize)) {
        return TpmRc::kPolicyCcp;
    }

    copyBytes(target->image.data.data() + offset, data, length);
    target->image.written = true;
    target->image.committed = true;

    recordCallerNonce(session, request.nonceCaller);
    session->consumed = !request.continueSession;
    if (request.continueSession &&
        session->credential.type == SessionType::kPolicy) {
        session->policyDigest.fill(0u);
        session->pcrBound = false;
        session->pcrMask = 0u;
    }
    session->credential.nonceTpm = mintNonce();
    if (!request.continueSession) {
        flushSession(session->credential.handle);
    }
    return TpmRc::kSuccess;
}

TpmRc Tpm2Nv::nvReadAuthorized(const HmacAuthRequest& request,
                               const Digest& hmac, std::uint16_t offset,
                               std::uint8_t* output, std::uint16_t length) {
    SessionSlot* session = nullptr;
    NvSlot* target = nullptr;
    TpmRc rc = authorize(request, hmac, false, session, target);
    if (rc != TpmRc::kSuccess || session == nullptr || target == nullptr) {
        return rc;
    }
    if (output == nullptr) {
        return TpmRc::kBadParam;
    }
    if (request.commandCode != kCcNvRead) {
        return TpmRc::kPolicyCcp;
    }
    const std::uint32_t span =
        static_cast<std::uint32_t>(offset) +
        static_cast<std::uint32_t>(length);
    if (span > static_cast<std::uint32_t>(target->image.dataSize)) {
        return TpmRc::kNvRange;
    }
    const Digest expectedCp =
        cpHashNvRead(target->image.handle, target->image.handle, offset,
                     length);
    if (!constantTimeEquals(expectedCp.data(), request.cpHash.data(),
                            kDigestSize)) {
        return TpmRc::kPolicyCcp;
    }

    copyBytes(output, target->image.data.data() + offset, length);

    recordCallerNonce(session, request.nonceCaller);
    session->consumed = !request.continueSession;
    if (request.continueSession &&
        session->credential.type == SessionType::kPolicy) {
        session->policyDigest.fill(0u);
        session->pcrBound = false;
        session->pcrMask = 0u;
    }
    session->credential.nonceTpm = mintNonce();
    if (!request.continueSession) {
        flushSession(session->credential.handle);
    }
    return TpmRc::kSuccess;
}

TpmRc Tpm2Nv::checkFirmwareVersion(std::uint32_t counterHandle,
                                   std::uint64_t candidateVersion,
                                   bool& allowed) const {
    allowed = false;
    const NvSlot* target = findNv(counterHandle);
    if (target == nullptr) {
        return TpmRc::kHandle;
    }
    if ((target->image.attributes & kNvCounter) == 0u) {
        return TpmRc::kAttributes;
    }
    allowed = candidateVersion >= target->image.counterValue;
    return allowed ? TpmRc::kSuccess : TpmRc::kRollback;
}

TpmRc Tpm2Nv::snapshot(Snapshot& image) const {
    image = Snapshot{};
    image.clockMs = clockMs_;
    image.failedAuths = failedAuths_;
    image.lockoutUntilMs = lockoutUntilMs_;
    image.lockoutActive = lockoutActive_;
    for (std::size_t i = 0u; i < TPM2NV_PCR_COUNT; ++i) {
        image.pcrs[i] = pcrs_[i];
    }
    for (std::size_t i = 0u; i < TPM2NV_MAX_NV_INDEXES; ++i) {
        image.nv[i] = nvSlots_[i].image;
    }
    return TpmRc::kSuccess;
}

TpmRc Tpm2Nv::restore(const Snapshot& image) {
    // Monotonicity is enforced even across snapshot/restore: a stored image
    // must never move a committed counter below the current committed value.
    for (std::size_t i = 0u; i < TPM2NV_MAX_NV_INDEXES; ++i) {
        if (!image.nv[i].defined) {
            continue;
        }
        const NvSlot* current = findNv(image.nv[i].handle);
        if (current != nullptr &&
            (current->image.attributes & kNvCounter) != 0u &&
            image.nv[i].committedCounterValue <
                current->image.counterValue) {
            return TpmRc::kRollback;
        }
    }
    clockMs_ = image.clockMs;
    failedAuths_ = image.failedAuths;
    lockoutUntilMs_ = image.lockoutUntilMs;
    lockoutActive_ = image.lockoutActive;
    for (std::size_t i = 0u; i < TPM2NV_PCR_COUNT; ++i) {
        pcrs_[i] = image.pcrs[i];
    }
    for (std::size_t i = 0u; i < TPM2NV_MAX_NV_INDEXES; ++i) {
        nvSlots_[i].image = image.nv[i];
    }
    for (std::size_t i = 0u; i < TPM2NV_MAX_SESSIONS; ++i) {
        sessions_[i] = SessionSlot{};
    }
    nextSessionHandle_ = kFirstSessionHandle;
    return TpmRc::kSuccess;
}

void Tpm2Nv::commitOrderlyState() {
    for (std::size_t i = 0u; i < TPM2NV_MAX_NV_INDEXES; ++i) {
        NvImage& image = nvSlots_[i].image;
        if (image.defined && (image.attributes & kNvOrderly) != 0u) {
            image.committedCounterValue = image.counterValue;
            image.committed = true;
        }
    }
}

void Tpm2Nv::powerCycle() {
    // Per TPM 2.0 Part 1 (orderly NV), uncommitted ORDERLY counter changes
    // do not survive a power loss; ordinary counters are durable immediately.
    for (std::size_t i = 0u; i < TPM2NV_MAX_NV_INDEXES; ++i) {
        NvImage& image = nvSlots_[i].image;
        if (image.defined && (image.attributes & kNvOrderly) != 0u &&
            !image.committed) {
            image.counterValue = image.committedCounterValue;
            std::uint8_t encoded[8]{};
            for (std::size_t byte = 0u; byte < 8u; ++byte) {
                const unsigned int shift =
                    static_cast<unsigned int>((7u - byte) * 8u);
                encoded[byte] = static_cast<std::uint8_t>(
                    (image.counterValue >> shift) & 0xffu);
            }
            copyBytes(image.data.data(), encoded, sizeof(encoded));
            image.committed = true;
        }
    }
    for (std::size_t i = 0u; i < TPM2NV_MAX_SESSIONS; ++i) {
        sessions_[i] = SessionSlot{};
    }
    nextSessionHandle_ = kFirstSessionHandle;
    lockoutActive_ = false;
    failedAuths_ = 0u;
}

} // namespace tpm2nv
