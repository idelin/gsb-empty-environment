#include "gpon/key_manager.hpp"

#include <string>
#include <cstring>

#include "gpon/counter.hpp"

namespace gponsec {

const char* keyPhaseName(KeyPhase phase) {
    switch (phase) {
        case KeyPhase::NoKey: return "NoKey";
        case KeyPhase::Active: return "Active";
        case KeyPhase::ExchangeOpen: return "ExchangeOpen";
        case KeyPhase::ShadowReady: return "ShadowReady";
        case KeyPhase::SwitchScheduled: return "SwitchScheduled";
    }
    return "Unknown";
}

void KeySlot::load(const Key128& key, uint64_t generation) {
    key_.assign(key);
    cipher_.setKey128(key);
    generation_ = generation;
    valid_ = true;
}

void KeySlot::zeroize() {
    key_.zeroize();
    cipher_.zeroize();
    valid_ = false;
    generation_ = 0;
}

bool KeySlot::isZeroized() const {
    return !valid_ && key_.isZeroized() && cipher_.isZeroized();
}

void KeyFragmentCollector::reset() {
    haveFirst_ = false;
    haveSecond_ = false;
    keyIndex_ = 0;
    keyIndexKnown_ = false;
    first_.fill(0);
    second_.fill(0);
    firstCopies_ = 0;
    secondCopies_ = 0;
}

Status KeyFragmentCollector::collect(const ploam::KeyFragment& fragment, bool& complete) {
    complete = false;
    if (fragment.fragmentIndex != ploam::KEY_FRAGMENT_FIRST &&
        fragment.fragmentIndex != ploam::KEY_FRAGMENT_SECOND) {
        return Status::failure(GponError::MalformedMessage, "bad key fragment index");
    }

    if (!keyIndexKnown_) {
        keyIndex_ = fragment.keyIndex;
        keyIndexKnown_ = true;
    } else if (keyIndex_ != fragment.keyIndex) {
        return Status::failure(GponError::FragmentConflict,
                               "Key_Index mismatch across key fragments");
    }

    if (fragment.fragmentIndex == ploam::KEY_FRAGMENT_FIRST) {
        if (haveFirst_) {
            if (!constantTimeEqual(first_.data(), fragment.piece.data(),
                                   ploam::KEY_PART_SIZE)) {
                return Status::failure(GponError::FragmentConflict,
                                       "conflicting first key fragment copy");
            }
        } else {
            first_ = fragment.piece;
            haveFirst_ = true;
        }
        ++firstCopies_;
    } else {
        if (haveSecond_) {
            if (!constantTimeEqual(second_.data(), fragment.piece.data(),
                                   ploam::KEY_PART_SIZE)) {
                return Status::failure(GponError::FragmentConflict,
                                       "conflicting second key fragment copy");
            }
        } else {
            second_ = fragment.piece;
            haveSecond_ = true;
        }
        ++secondCopies_;
    }

    complete = haveFirst_ && haveSecond_;
    return Status::success();
}

unsigned KeyFragmentCollector::copyCount(uint8_t fragmentIndex) const {
    return fragmentIndex == ploam::KEY_FRAGMENT_FIRST ? firstCopies_ : secondCopies_;
}

Key128 KeyFragmentCollector::assembledKey() const {
    return ploam::assembleKey(first_, second_);
}

Status KeyActivationManager::oltBeginExchange() {
    if (phase_ == KeyPhase::SwitchScheduled) {
        return Status::failure(GponError::KeyStateError,
                               "cannot start a new exchange while a switch is armed");
    }
    collector_.reset();
    if (shadow_.valid()) {
        shadow_.zeroize();
        ++zeroizationCount_;
    }
    pendingKeyIndex_ = 0;
    switchTargetSfc_ = 0;
    phase_ = KeyPhase::ExchangeOpen;
    return Status::success();
}

Status KeyActivationManager::oltCollectFragment(const ploam::KeyFragment& fragment) {
    if (phase_ != KeyPhase::ExchangeOpen && phase_ != KeyPhase::ShadowReady) {
        return Status::failure(GponError::KeyStateError,
                               "unexpected Encryption_Key fragment in phase " +
                                   std::string(keyPhaseName(phase_)));
    }

    bool complete = false;
    const Status status = collector_.collect(fragment, complete);
    if (!status.ok()) {
        return status;
    }

    if (complete && phase_ == KeyPhase::ExchangeOpen) {
        const Key128 key = collector_.assembledKey();
        pendingKeyIndex_ = collector_.keyIndex();
        shadow_.load(key, generation_ + 1);
        phase_ = KeyPhase::ShadowReady;
    }
    return Status::success();
}

uint8_t KeyActivationManager::onuAcceptGeneratedKey(const Key128& key) {
    if (shadow_.valid()) {
        shadow_.zeroize();
        ++zeroizationCount_;
    }
    const uint8_t index = onuNextKeyIndex_++;
    pendingKeyIndex_ = index;
    shadow_.load(key, generation_ + 1);
    switchTargetSfc_ = 0;
    phase_ = KeyPhase::ShadowReady;
    return index;
}

uint32_t KeyActivationManager::scheduleTarget(uint32_t currentSfc, uint32_t leadFrames) {
    return ((currentSfc & GPON_SFC_MASK) + leadFrames) & GPON_SFC_MASK;
}

Status KeyActivationManager::validateSwitchTarget(uint32_t currentSfc,
                                                   uint32_t targetSfc,
                                                   uint32_t maxLead) {
    const uint32_t current = currentSfc & GPON_SFC_MASK;
    const uint32_t target = targetSfc & GPON_SFC_MASK;
    uint32_t distance = 0;
    if (target >= current) {
        distance = target - current;
    } else {
        distance = target + GPON_SFC_MOD - current;
    }
    if (distance == 0) {
        return Status::failure(GponError::SwitchTimeInPast,
                               "switch target SFC is the current frame");
    }
    if (distance > maxLead || distance >= GPON_SFC_MOD) {
        return Status::failure(GponError::SwitchTimeInPast,
                               "switch target SFC is too far ahead or in the past");
    }
    return Status::success();
}

Status KeyActivationManager::oltScheduleSwitch(uint8_t keyIndex,
                                                uint32_t currentSfc,
                                                uint32_t targetSfc) {
    if (phase_ != KeyPhase::ShadowReady || !shadow_.valid()) {
        return Status::failure(GponError::KeyStateError,
                               "no assembled shadow key ready for switch");
    }
    if (keyIndex != pendingKeyIndex_) {
        return Status::failure(GponError::SwitchTimeConflict,
                               "Key_Index does not match the assembled key");
    }
    const Status validation = validateSwitchTarget(currentSfc, targetSfc);
    if (!validation.ok()) {
        return validation;
    }
    switchTargetSfc_ = targetSfc & GPON_SFC_MASK;
    phase_ = KeyPhase::SwitchScheduled;
    return Status::success();
}

SwitchTimeAcceptance KeyActivationManager::onuReceiveSwitchTime(uint8_t keyIndex,
                                                                uint32_t targetSfc,
                                                                uint32_t currentSfc) {
    SwitchTimeAcceptance acceptance;
    const uint32_t target = targetSfc & GPON_SFC_MASK;

    if (phase_ == KeyPhase::SwitchScheduled) {
        if (keyIndex == pendingKeyIndex_ && target == switchTargetSfc_) {
            acceptance.status = Status::success();
            acceptance.duplicate = true;
            return acceptance;
        }
        acceptance.status = Status::failure(GponError::SwitchTimeConflict,
                                            "conflicting Key_Switching_Time");
        return acceptance;
    }

    if (phase_ != KeyPhase::ShadowReady || !shadow_.valid()) {
        acceptance.status = Status::failure(GponError::KeyStateError,
                                           "switch time before key delivery");
        return acceptance;
    }
    if (keyIndex != pendingKeyIndex_) {
        acceptance.status = Status::failure(GponError::SwitchTimeConflict,
                                           "Key_Index does not match shadow key");
        return acceptance;
    }

    acceptance.status = validateSwitchTarget(currentSfc, target);
    if (!acceptance.status.ok()) {
        return acceptance;
    }
    switchTargetSfc_ = target;
    phase_ = KeyPhase::SwitchScheduled;
    acceptance.duplicate = false;
    return acceptance;
}

void KeyActivationManager::noteAcknowledge(uint8_t referencedType, uint8_t keyIndex) {
    (void)referencedType;
    (void)keyIndex;
    ++acknowledgeCount_;
}

KeySwitchEvent KeyActivationManager::onFrame(uint32_t sfc) {
    KeySwitchEvent event;
    event.targetSfc = switchTargetSfc_;
    event.zeroizationCount = zeroizationCount_;

    if (phase_ != KeyPhase::SwitchScheduled) {
        return event;
    }
    if ((sfc & GPON_SFC_MASK) != switchTargetSfc_) {
        return event;
    }

    // Target frame reached: atomically promote shadow -> active. The previous
    // active key material is expired and must be zeroized first.
    if (active_.valid()) {
        active_.zeroize();
        ++zeroizationCount_;
    }

    Key128 newKey = shadow_.keyBytes();
    const uint64_t newGeneration = ++generation_;
    active_.load(newKey, newGeneration);
    // The promotion copied the key into the active slot; wipe this transient
    // stack copy so no second plaintext key image lingers in the frame path.
    secureZero(newKey.data(), newKey.size());

    // The shadow register holds a second copy of the new key (and its AES
    // schedule); wipe it now that the active register owns the key.
    shadow_.zeroize();
    ++zeroizationCount_;

    activeKeyIndex_ = pendingKeyIndex_;
    pendingKeyIndex_ = 0;
    switchTargetSfc_ = 0;
    phase_ = KeyPhase::Active;
    ++activationCount_;

    event.switched = true;
    event.generation = newGeneration;
    event.keyIndex = activeKeyIndex_;
    event.targetSfc = sfc & GPON_SFC_MASK;
    event.zeroizationCount = zeroizationCount_;
    return event;
}

void KeyActivationManager::reset() {
    active_.zeroize();
    shadow_.zeroize();
    collector_.reset();
    phase_ = KeyPhase::NoKey;
    activeKeyIndex_ = 0;
    pendingKeyIndex_ = 0;
    onuNextKeyIndex_ = 0;
    switchTargetSfc_ = 0;
    generation_ = 0;
    activationCount_ = 0;
    zeroizationCount_ = 0;
    acknowledgeCount_ = 0;
}

} // namespace gponsec
