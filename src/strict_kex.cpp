#include "sshv/strict_kex.hpp"

namespace sshv {

StrictKexMachine::StrictKexMachine(StrictKexConfig config) : config_(config) {}

StrictKexMachine::DirectionState& StrictKexMachine::state(Direction direction) {
    return states_[static_cast<std::size_t>(direction)];
}

const StrictKexMachine::DirectionState& StrictKexMachine::state(Direction direction) const {
    return states_[static_cast<std::size_t>(direction)];
}

void StrictKexMachine::fail(Error error) {
    if (fatal_ == Error::Ok) {
        fatal_ = error;
    }
}

bool StrictKexMachine::isKexWindowMessage(std::uint8_t type) {
    return type >= static_cast<std::uint8_t>(SSH_MSG_KEXDH_INIT) &&
           type <= static_cast<std::uint8_t>(SSH_MSG_KEX_DHGEX_REPLY);
}

void StrictKexMachine::ingestKexInit(Direction direction, const KexInitMessage& kex) {
    DirectionState& current = state(direction);
    const std::vector<std::string>& kexAlgorithms = kex.algorithms.kex;

    if (direction == Direction::Client) {
        const MarkerInfo strict = findMarker(kexAlgorithms, kStrictClientMarker);
        negotiation_.clientStrictMarker = strict.present;
        negotiation_.clientStrictMarkerFirst = strict.first;
        current.strictMarker = strict.present;
        current.strictMarkerFirst = strict.first;
        negotiation_.clientExtInfo = containsName(kexAlgorithms, kExtInfoClientIndicator);
        current.extAdvertised = negotiation_.clientExtInfo;
    } else {
        const MarkerInfo strict = findMarker(kexAlgorithms, kStrictServerMarker);
        negotiation_.serverStrictMarker = strict.present;
        negotiation_.serverStrictMarkerFirst = strict.first;
        current.strictMarker = strict.present;
        current.strictMarkerFirst = strict.first;
        negotiation_.serverExtInfo = containsName(kexAlgorithms, kExtInfoServerIndicator);
        current.extAdvertised = negotiation_.serverExtInfo;
    }
}

void StrictKexMachine::armExtInfo(DirectionState& current) {
    if (config_.checkExtInfo && current.extAdvertised) {
        current.awaitExtInfo = true;
    }
}

Error StrictKexMachine::onClearPacket(Direction direction,
                                      std::uint32_t seq,
                                      std::uint8_t messageType,
                                      const KexInitMessage* kex) {
    if (fatal_ != Error::Ok) {
        return fatal_;
    }

    DirectionState& current = state(direction);

    // Transport sequence numbers must be contiguous in the cleartext epoch.
    if (seq != current.clearSeq) {
        fail(Error::SequenceDiscontinuity);
        return fatal_;
    }
    ++current.clearSeq;

    if (current.phase == ClearPhase::ExpectKexInit) {
        // Terrapin prefix-truncation defense: the very first binary packet
        // (sequence 0) of an SSH-2.0 exchange must be KEXINIT. An injected
        // SSH_MSG_IGNORE/DEBUG/UNIMPLEMENTED here is the attack signature.
        if (messageType != static_cast<std::uint8_t>(SSH_MSG_KEXINIT)) {
            fail(Error::FirstPacketNotKexInit);
            return fatal_;
        }
        if (kex == nullptr) {
            fail(Error::KexInitMalformed);
            return fatal_;
        }
        ingestKexInit(direction, *kex);
        current.phase = ClearPhase::KexWindow;
        return Error::Ok;
    }

    if (current.phase == ClearPhase::NewKeysDone) {
        // No plaintext frame may follow NEWKEYS; subsequent traffic is encrypted.
        fail(Error::UnexpectedMessageOrder);
        return fatal_;
    }

    // phase == KexWindow: KEXINIT has been seen, NEWKEYS has not arrived yet.
    if (messageType == static_cast<std::uint8_t>(SSH_MSG_NEWKEYS)) {
        current.newKeys = true;
        // Strict KEX is armed connection-wide once both role markers are seen;
        // a direction whose own KEXINIT carries its first-position marker is
        // also held to the reset rule, which keeps single-direction/batch audit
        // ordering deterministic.
        const bool strictArmed =
            negotiation_.strictEnabled() || current.strictMarkerFirst;
        if (strictArmed) {
            // Force the new epoch's send/receive sequence numbers back to zero
            // so the first encrypted packet carries sequence 0.
            current.resetDone = true;
            current.postSeq = 0;
        } else {
            // Legacy behavior: sequence numbers continue across NEWKEYS.
            current.postSeq = current.clearSeq;
        }
        current.phase = ClearPhase::NewKeysDone;
        armExtInfo(current);
        return Error::Ok;
    }

    if (messageType == static_cast<std::uint8_t>(SSH_MSG_DISCONNECT)) {
        current.disconnectSeen = true;
        return Error::Ok;
    }

    if (messageType == static_cast<std::uint8_t>(SSH_MSG_IGNORE) ||
        messageType == static_cast<std::uint8_t>(SSH_MSG_UNIMPLEMENTED) ||
        messageType == static_cast<std::uint8_t>(SSH_MSG_DEBUG)) {
        // Under Strict KEX these silently-discarded control messages are
        // forbidden anywhere before NEWKEYS. The rule is armed by the joint
        // marker negotiation or by this direction's own first-position marker
        // (which also makes single-direction audit detection deterministic).
        const bool strictArmed =
            negotiation_.strictEnabled() || current.strictMarkerFirst;
        if (config_.enforceWindowControls && strictArmed) {
            fail(Error::ForbiddenMessageBeforeNewKeys);
            return fatal_;
        }
        return Error::Ok;
    }

    if (isKexWindowMessage(messageType)) {
        return Error::Ok;
    }

    fail(Error::UnexpectedMessageOrder);
    return fatal_;
}

Error StrictKexMachine::onEncrypted(Direction direction,
                                   std::uint32_t seq,
                                   std::uint8_t messageType) {
    if (fatal_ != Error::Ok) {
        return fatal_;
    }

    DirectionState& current = state(direction);
    if (!current.newKeys) {
        fail(Error::UnexpectedMessageOrder);
        return fatal_;
    }

    if (seq != current.postSeq) {
        const bool strictArmed =
            negotiation_.strictEnabled() || current.strictMarkerFirst;
        if (strictArmed && config_.requireSequenceReset) {
            fail(Error::SequenceNotReset);
        } else {
            fail(Error::SequenceDiscontinuity);
        }
        return fatal_;
    }
    ++current.postSeq;

    if (current.awaitExtInfo) {
        if (messageType == static_cast<std::uint8_t>(SSH_MSG_EXT_INFO)) {
            current.awaitExtInfo = false;
            current.extReceived = true;
        } else {
            // The EXT_INFO message negotiated via ext-info-c/ext-info-s was
            // replaced or silently stripped by the attacker/truncation.
            fail(Error::ExtInfoStripped);
            return fatal_;
        }
    }

    return Error::Ok;
}

Error StrictKexMachine::onStreamEnd(Direction direction) {
    if (fatal_ != Error::Ok) {
        return fatal_;
    }
    DirectionState& current = state(direction);
    if (current.awaitExtInfo) {
        fail(Error::ExtInfoMissing);
        return fatal_;
    }
    return Error::Ok;
}

std::uint32_t StrictKexMachine::clearExpectedSeq(Direction direction) const {
    return state(direction).clearSeq;
}

std::uint32_t StrictKexMachine::postNewkeysExpectedSeq(Direction direction) const {
    return state(direction).postSeq;
}

bool StrictKexMachine::newKeysSeen(Direction direction) const {
    return state(direction).newKeys;
}

bool StrictKexMachine::sequenceResetDone(Direction direction) const {
    return state(direction).resetDone;
}

bool StrictKexMachine::extInfoAwaiting(Direction direction) const {
    return state(direction).awaitExtInfo;
}

bool StrictKexMachine::extInfoReceived(Direction direction) const {
    return state(direction).extReceived;
}

}  // namespace sshv
