#include "link16/cvll.hpp"

#include "link16/crypto.hpp"

#include <utility>

namespace link16 {

namespace {

constexpr uint8_t kCvllDomain[] = "LINK16/CVLL/v1";

std::array<uint8_t, kKeySize> deriveCvll(const std::array<uint8_t, kKeySize>& rootKey,
                                         KeyLayer layer, uint32_t periodId) {
    crypto::HmacSha256 prf(rootKey);
    prf.update(kCvllDomain, sizeof(kCvllDomain) - 1);
    const uint8_t layerByte = static_cast<uint8_t>(layer);
    prf.update(&layerByte, 1);
    uint8_t periodBytes[4];
    crypto::writeBe32(periodBytes, periodId);
    prf.update(periodBytes, sizeof(periodBytes));
    return prf.finalize();
}

} // namespace

CvllLayer::CvllLayer(KeyLayer layer, const std::array<uint8_t, kKeySize>& rootKey,
                     uint64_t rotationSlots)
    : layer_(layer),
      rootKey_(rootKey),
      rotationSlots_(rotationSlots == 0 ? 1 : rotationSlots),
      activePeriodId_(0),
      started_(false) {}

uint32_t CvllLayer::expectedPeriod(uint64_t linearSlot) const {
    return static_cast<uint32_t>(linearSlot / rotationSlots_);
}

uint64_t CvllLayer::rotationSlots() const {
    return rotationSlots_;
}

CvllGeneration CvllLayer::makeGeneration(uint32_t periodId) const {
    CvllGeneration generation;
    generation.layer = layer_;
    generation.periodId = periodId;
    generation.cvll = deriveCvll(rootKey_, layer_, periodId);
    generation.validFrom = static_cast<uint64_t>(periodId) * rotationSlots_;
    generation.validUntil = generation.validFrom + rotationSlots_;
    generation.state = CvllState::Pending;
    return generation;
}

CvllGeneration& CvllLayer::ensureGeneration(uint32_t periodId) {
    for (CvllGeneration& generation : generations_) {
        if (generation.periodId == periodId) {
            return generation;
        }
    }
    generations_.push_back(makeGeneration(periodId));
    return generations_.back();
}

std::vector<CvllRotationEvent> CvllLayer::advanceTo(uint64_t linearSlot) {
    std::vector<CvllRotationEvent> events;
    const uint32_t targetPeriod = expectedPeriod(linearSlot);

    if (!started_) {
        CvllGeneration& current = ensureGeneration(targetPeriod);
        current.state = CvllState::Active;
        activePeriodId_ = targetPeriod;
        started_ = true;
        return events;
    }

    if (targetPeriod == activePeriodId_) {
        return events;
    }
    if (targetPeriod < activePeriodId_) {
        // Clock regression is never applied to lifecycle state; inbound
        // validation is schedule-based and the window rejects old coordinates.
        return events;
    }

    for (uint32_t period = activePeriodId_; period < targetPeriod; ++period) {
        CvllGeneration& outgoing = ensureGeneration(period);
        outgoing.state = CvllState::Expired;

        const uint32_t nextPeriod = period + 1;
        CvllGeneration& incoming = ensureGeneration(nextPeriod);
        incoming.state =
            (nextPeriod == targetPeriod) ? CvllState::Active : CvllState::Expired;

        CvllRotationEvent event;
        event.layer = layer_;
        event.oldPeriodId = period;
        event.newPeriodId = nextPeriod;
        event.atLinearSlot = static_cast<uint64_t>(nextPeriod) * rotationSlots_;
        events.push_back(event);
        pendingEvents_.push_back(event);
    }

    activePeriodId_ = targetPeriod;
    return events;
}

const CvllGeneration& CvllLayer::active() const {
    for (const CvllGeneration& generation : generations_) {
        if (generation.periodId == activePeriodId_) {
            return generation;
        }
    }
    static const CvllGeneration empty;
    return empty;
}

const CvllGeneration* CvllLayer::generation(uint32_t periodId) const {
    for (const CvllGeneration& generation : generations_) {
        if (generation.periodId == periodId) {
            return &generation;
        }
    }
    return nullptr;
}

bool CvllLayer::periodValidAt(uint32_t periodId, uint64_t linearSlot) const {
    return expectedPeriod(linearSlot) == periodId;
}

std::array<uint8_t, kKeySize> CvllLayer::keyForPeriod(uint32_t periodId) const {
    return deriveCvll(rootKey_, layer_, periodId);
}

std::vector<CvllRotationEvent> CvllLayer::drainEvents() {
    std::vector<CvllRotationEvent> events;
    events.swap(pendingEvents_);
    return events;
}

void CvllLayer::reset() {
    generations_.clear();
    pendingEvents_.clear();
    activePeriodId_ = 0;
    started_ = false;
}

CvllManager::CvllManager(const RootKeyMaterial& roots,
                         uint64_t transportRotationSlots,
                         uint64_t messageRotationSlots)
    : transport_(KeyLayer::Transport, roots.transportRoot, transportRotationSlots),
      message_(KeyLayer::Message, roots.messageRoot, messageRotationSlots) {}

std::vector<CvllRotationEvent> CvllManager::advanceClock(uint64_t linearSlot) {
    std::vector<CvllRotationEvent> events = transport_.advanceTo(linearSlot);
    const std::vector<CvllRotationEvent> messageEvents = message_.advanceTo(linearSlot);
    events.insert(events.end(), messageEvents.begin(), messageEvents.end());
    return events;
}

void CvllManager::reset() {
    transport_.reset();
    message_.reset();
}

CvllLayer& CvllManager::transport() {
    return transport_;
}

CvllLayer& CvllManager::message() {
    return message_;
}

const CvllLayer& CvllManager::transport() const {
    return transport_;
}

const CvllLayer& CvllManager::message() const {
    return message_;
}

bool CvllManager::checkPeriods(uint32_t transportPeriodId, uint32_t messagePeriodId,
                               uint64_t linearSlot) const {
    return transport_.periodValidAt(transportPeriodId, linearSlot) &&
           message_.periodValidAt(messagePeriodId, linearSlot);
}

std::array<uint8_t, kKeySize> CvllManager::transportKey(uint32_t periodId) const {
    return transport_.keyForPeriod(periodId);
}

std::array<uint8_t, kKeySize> CvllManager::messageKey(uint32_t periodId) const {
    return message_.keyForPeriod(periodId);
}

} // namespace link16
