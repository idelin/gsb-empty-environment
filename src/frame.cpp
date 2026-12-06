#include "av2/frame.hpp"

#include "av2/crypto.hpp"
#include "av2/set_key.hpp"
#include "av2/wire.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace av2 {
namespace {

bool replayWindowCanAccept(std::uint32_t highest,
                           std::uint64_t bitmap,
                           std::uint32_t pks) noexcept {
    if (pks == 0) {
        return false;
    }
    if (highest == 0 || pks > highest) {
        return true;
    }
    const std::uint32_t distance = highest - pks;
    if (distance >= 64U) {
        return false;
    }
    return (bitmap & (1ULL << distance)) == 0;
}

bool replayWindowCommit(std::uint32_t& highest,
                        std::uint64_t& bitmap,
                        std::uint32_t pks) noexcept {
    if (!replayWindowCanAccept(highest, bitmap, pks)) {
        return false;
    }
    if (highest == 0 || pks > highest) {
        const std::uint64_t shift = highest == 0 ? 0 : pks - highest;
        if (shift >= 64U) {
            bitmap = 0;
        } else {
            bitmap <<= shift;
        }
        bitmap |= 1ULL;
        highest = pks;
        return true;
    }
    bitmap |= 1ULL << (highest - pks);
    return true;
}

Bytes buildAuthInput(std::uint16_t staTei,
                     const Nid& nid,
                     std::uint8_t eks,
                     std::uint32_t pks,
                     const Iv& iv,
                     const std::uint8_t* ciphertext,
                     std::size_t ciphertextSize) {
    Bytes input;
    input.reserve(2 + nid.size() + 1 + 4 + iv.size() + ciphertextSize);
    appendU16Le(input, staTei);
    input.insert(input.end(), nid.begin(), nid.end());
    input.push_back(eks & 0x0FU);
    appendU32Le(input, pks);
    input.insert(input.end(), iv.begin(), iv.end());
    if (ciphertextSize != 0) {
        input.insert(input.end(), ciphertext, ciphertext + ciphertextSize);
    }
    return input;
}

}  // namespace

bool ReplayWindow::canAccept(std::uint32_t pks) const noexcept {
    return replayWindowCanAccept(highest_, bitmap_, pks);
}

void ReplayWindow::commit(std::uint32_t pks) noexcept {
    (void)replayWindowCommit(highest_, bitmap_, pks);
}

bool ReplayWindow::accept(std::uint32_t pks) noexcept {
    return replayWindowCommit(highest_, bitmap_, pks);
}

FramePlane::FramePlane(const Nid& nid) noexcept : nid_(maskNid(nid)) {}

FramePlane::~FramePlane() {
    for (Slot& slot : slots_) {
        secureZero(slot.key.data(), slot.key.size());
        slot.loaded = false;
    }
    windows_.clear();
    txSequences_.clear();
}

ReplayWindow& FramePlane::replayWindow(std::uint16_t staTei,
                                       std::uint8_t eks) {
    return windows_[std::make_pair(staTei, eks)];
}

FrameResult FramePlane::openFrame(std::uint16_t staTei,
                                  const Bytes& frame,
                                  Bytes& plaintext) {
    secureZero(plaintext.data(), plaintext.size());
    plaintext.clear();
    if (frame.size() < 5) {
        return FrameResult::Rejected;
    }
    const std::uint8_t eks = frame[0];
    if ((eks & 0xF0U) != 0) {
        return FrameResult::Rejected;
    }
    const std::uint32_t pks = readU32Le(frame.data() + 1);
    if (pks == 0) {
        return FrameResult::Rejected;
    }

    if (eks == kPlaintextEks) {
        if (secureMode_) {
            return FrameResult::Rejected;
        }
        Bytes candidate(frame.begin() + 5, frame.end());
        if (!replayWindow(staTei, eks).accept(pks)) {
            return FrameResult::Rejected;
        }
        plaintext = std::move(candidate);
        return FrameResult::Accepted;
    }

    if (eks >= kEksSlotCount || !slots_[eks].loaded) {
        return FrameResult::Rejected;
    }

    constexpr std::size_t kPrefix = 5U + 16U;
    constexpr std::size_t kTagSize = 32U;
    if (frame.size() < kPrefix + 16U + kTagSize) {
        return FrameResult::Rejected;
    }
    const std::size_t ciphertextSize = frame.size() - kPrefix - kTagSize;
    if (ciphertextSize == 0 || ciphertextSize % 16U != 0) {
        return FrameResult::Rejected;
    }

    Iv iv{};
    std::memcpy(iv.data(), frame.data() + 5, iv.size());
    const std::uint8_t* ciphertext = frame.data() + kPrefix;
    const std::uint8_t* receivedTag = frame.data() + frame.size() - kTagSize;

    Key128 key = slots_[eks].key;
    Digest256 authKey = deriveFrameAuthKey(key);
    Bytes authInput =
        buildAuthInput(staTei, nid_, eks, pks, iv, ciphertext,
                       ciphertextSize);
    const Digest256 expectedTag =
        hmacSha256(authKey.data(), authKey.size(), authInput.data(),
                   authInput.size());
    const bool authenticated =
        constantTimeEqual(receivedTag, expectedTag.data(), expectedTag.size());

    secureZero(authKey.data(), authKey.size());
    secureZero(authInput.data(), authInput.size());
    if (!authenticated) {
        secureZero(key.data(), key.size());
        return FrameResult::Rejected;
    }
    if (!replayWindow(staTei, eks).accept(pks)) {
        secureZero(key.data(), key.size());
        return FrameResult::Rejected;
    }

    Bytes candidate;
    const CbcStatus status =
        aes128CbcDecryptPkcs7(key, iv, ciphertext, ciphertextSize, candidate);
    secureZero(key.data(), key.size());
    if (status != CbcStatus::Ok) {
        secureZero(candidate.data(), candidate.size());
        return FrameResult::Rejected;
    }
    plaintext = std::move(candidate);
    return FrameResult::Accepted;
}

bool FramePlane::sealFrame(std::uint16_t staTei,
                           std::uint8_t eks,
                           std::uint32_t pks,
                           const Bytes& plaintext,
                           const Iv& iv,
                           Bytes& frame) const {
    if (eks >= kEksSlotCount || eks == kPlaintextEks || !slots_[eks].loaded ||
        pks == 0) {
        return false;
    }

    Bytes ciphertext;
    Key128 key = slots_[eks].key;
    if (!aes128CbcEncryptPkcs7(key, iv, plaintext.data(), plaintext.size(),
                               ciphertext)) {
        secureZero(key.data(), key.size());
        return false;
    }
    Digest256 authKey = deriveFrameAuthKey(key);
    Bytes authInput =
        buildAuthInput(staTei, nid_, eks, pks, iv, ciphertext.data(),
                       ciphertext.size());
    const Digest256 tag =
        hmacSha256(authKey.data(), authKey.size(), authInput.data(),
                   authInput.size());

    Bytes result;
    result.reserve(5 + iv.size() + ciphertext.size() + tag.size());
    result.push_back(eks);
    appendU32Le(result, pks);
    result.insert(result.end(), iv.begin(), iv.end());
    result.insert(result.end(), ciphertext.begin(), ciphertext.end());
    result.insert(result.end(), tag.begin(), tag.end());

    secureZero(ciphertext.data(), ciphertext.size());
    secureZero(key.data(), key.size());
    secureZero(authKey.data(), authKey.size());
    secureZero(authInput.data(), authInput.size());
    frame = std::move(result);
    return true;
}

bool FramePlane::sealPlaintextFrame(std::uint16_t staTei,
                                    std::uint32_t pks,
                                    const Bytes& payload,
                                    Bytes& frame) const {
    (void)staTei;
    if (secureMode_ || pks == 0) {
        return false;
    }
    Bytes result;
    result.reserve(5 + payload.size());
    result.push_back(kPlaintextEks);
    appendU32Le(result, pks);
    result.insert(result.end(), payload.begin(), payload.end());
    frame = std::move(result);
    return true;
}

bool FramePlane::allocateTxPks(std::uint16_t staTei,
                               std::uint8_t eks,
                               std::uint32_t& pks) noexcept {
    if (eks >= kEksSlotCount) {
        return false;
    }
    TxSequence& sequence =
        txSequences_[std::make_pair(staTei, eks)];
    std::uint32_t next = sequence.last + 1U;
    if (next == 0) {
        next = 1U;
    }
    sequence.last = next;
    pks = next;
    return true;
}

bool FramePlane::installKey(std::uint8_t eks, const Key128& key) noexcept {
    if (eks >= kEksSlotCount || isZeroKey(key)) {
        return false;
    }
    if (hasActiveKey() && activeEks_ != eks) {
        secureZero(slots_[activeEks_].key.data(), slots_[activeEks_].key.size());
        slots_[activeEks_].loaded = false;
    }
    if (slots_[eks].loaded) {
        secureZero(slots_[eks].key.data(), slots_[eks].key.size());
    }
    std::memcpy(slots_[eks].key.data(), key.data(), key.size());
    slots_[eks].loaded = true;
    activeEks_ = eks;
    secureMode_ = true;
    return true;
}

void FramePlane::removeKey(std::uint8_t eks) noexcept {
    if (eks >= kEksSlotCount) {
        return;
    }
    secureZero(slots_[eks].key.data(), slots_[eks].key.size());
    slots_[eks].loaded = false;
    if (hasActiveKey() && activeEks_ == eks) {
        activeEks_ = kPlaintextEks;
    }
}

bool FramePlane::slotLoaded(std::uint8_t eks) const noexcept {
    return eks < kEksSlotCount && slots_[eks].loaded;
}

bool FramePlane::isSlotZeroized(std::uint8_t eks) const noexcept {
    if (eks >= kEksSlotCount || slots_[eks].loaded) {
        return false;
    }
    return isZeroKey(slots_[eks].key);
}

bool FramePlane::secureMode() const noexcept {
    return secureMode_;
}

bool FramePlane::hasActiveKey() const noexcept {
    return activeEks_ < kEksSlotCount;
}

std::uint8_t FramePlane::activeEks() const noexcept {
    return activeEks_;
}

const Nid& FramePlane::nid() const noexcept {
    return nid_;
}

}  // namespace av2
