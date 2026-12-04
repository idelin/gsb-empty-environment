// SPDX-License-Identifier: MIT
#include "kmip_guard/state_machine.hpp"

namespace kmip_guard {

bool LifecycleMachine::canTransition(KeyState from, KeyState to) noexcept {
    // Strictly forward edges in the KMIP lifecycle DAG. No edge leaves a
    // terminal state; no edge moves a state backwards or downgrades it.
    switch (from) {
        case KeyState::PreActive:
            return to == KeyState::Active ||
                   to == KeyState::Deactivated ||
                   to == KeyState::Compromised ||
                   to == KeyState::Destroyed;
        case KeyState::Active:
            return to == KeyState::Deactivated ||
                   to == KeyState::Compromised ||
                   to == KeyState::Destroyed;
        case KeyState::Deactivated:
            // A deactivated key may later be discovered compromised, or destroyed.
            return to == KeyState::Compromised ||
                   to == KeyState::Destroyed;
        case KeyState::Compromised:
            return to == KeyState::DestroyedCompromised;
        case KeyState::Destroyed:
        case KeyState::DestroyedCompromised:
            return false; // terminal: resurrection is impossible
    }
    return false;
}

KeyState LifecycleMachine::requireTransition(KeyState from, KeyState to) {
    if (!canTransition(from, to)) {
        throw LifecycleError(
            LifecycleErrorKind::IllegalTransition,
            "illegal KMIP state transition: " + std::string(keyStateName(from)) + "(" +
                std::to_string(keyStateToWire(from)) + ") -> " + keyStateName(to) + "(" +
                std::to_string(keyStateToWire(to)) + ")");
    }
    return to;
}

void LifecycleMachine::validateCompromiseDates(int64_t occurrenceDate,
                                              int64_t compromiseDate) {
    if (occurrenceDate != kNoTimestamp && compromiseDate != kNoTimestamp &&
        occurrenceDate > compromiseDate) {
        throw LifecycleError(
            LifecycleErrorKind::InvalidRevocationDates,
            "Compromise Occurrence Date (" + std::to_string(occurrenceDate) +
                ") must be <= Compromise Date (" + std::to_string(compromiseDate) + ")");
    }
}

void LifecycleMachine::activate(KeyRecord& record, int64_t nowSeconds) {
    requireTransition(record.state, KeyState::Active);
    record.state = KeyState::Active;
    if (record.activationDate == kNoTimestamp) {
        record.activationDate = nowSeconds;
    }
    if (record.initialDate == 0) {
        record.initialDate = nowSeconds;
    }
    ++record.revision;
}

void LifecycleMachine::revoke(KeyRecord& record,
                             RevokeReason reason,
                             int64_t nowSeconds,
                             int64_t occurrenceDate,
                             int64_t compromiseDate,
                             const std::string& message) {
    const KeyState target = revokeTargetState(reason);
    requireTransition(record.state, target);

    if (target == KeyState::Compromised) {
        const int64_t occurrence = (occurrenceDate != kNoTimestamp)
                                      ? occurrenceDate
                                      : record.compromiseOccurrenceDate;
        const int64_t declaredCompromise = (compromiseDate != kNoTimestamp)
                                              ? compromiseDate
                                              : (record.compromiseDate != kNoTimestamp
                                                     ? record.compromiseDate
                                                     : nowSeconds);
        validateCompromiseDates(occurrence, declaredCompromise);
        if (occurrence != kNoTimestamp) record.compromiseOccurrenceDate = occurrence;
        record.compromiseDate = declaredCompromise;
    } else {
        // Non-compromise revocation retires protection at the revocation instant.
        record.deactivationDate = nowSeconds;
    }

    if (!message.empty()) record.revocationMessage = message;
    record.state = target;
    ++record.revision;
}

void LifecycleMachine::destroy(KeyRecord& record, int64_t nowSeconds) {
    const KeyState target = (record.state == KeyState::Compromised)
                                ? KeyState::DestroyedCompromised
                                : KeyState::Destroyed;
    requireTransition(record.state, target);
    record.state = target;
    record.destroyDate = nowSeconds;
    ++record.revision;
}

} // namespace kmip_guard
