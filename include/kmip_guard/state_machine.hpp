// SPDX-License-Identifier: MIT
// One-way KMIP key lifecycle transition matrix and Revoke/Activate/Destroy
// rules. Terminal states (Destroyed, Destroyed Compromised) have no outgoing
// edges; reverse and downgrade transitions are rejected.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

#include "kmip_guard/types.hpp"

namespace kmip_guard {

enum class LifecycleErrorKind {
    IllegalTransition,        // edge not in the one-way matrix
    InvalidRevocationDates,   // Compromise Occurrence Date > Compromise Date
    InvalidStateCode,         // unknown wire state
    ObjectMissing,
};

class LifecycleError : public std::runtime_error {
public:
    LifecycleErrorKind kind;

    LifecycleError(LifecycleErrorKind kind, std::string message)
        : std::runtime_error(std::move(message)), kind(kind) {}
};

class LifecycleMachine {
public:
    // Explicit allow-list matrix. Returns false for every disallowed edge
    // (including any transition out of a terminal state and every reverse
    // / downgrade jump such as Destroyed|Compromised -> Active).
    static bool canTransition(KeyState from, KeyState to) noexcept;

    // Like canTransition but throws LifecycleError(IllegalTransition).
    static KeyState requireTransition(KeyState from, KeyState to);

    // Activate: only Pre-Active -> Active. Stamps Activation Date when absent.
    static void activate(KeyRecord& record, int64_t nowSeconds);

    // Revoke routing plus the mandated date invariant:
    //   Compromise Occurrence Date <= Compromise Date
    // Compromise reasons route to Compromised; all other reasons to Deactivated.
    // `occurrenceDate`/`compromiseDate` of kNoTimestamp mean "use the record's
    // existing value" / "use `nowSeconds`" respectively.
    static void revoke(KeyRecord& record,
                      RevokeReason reason,
                      int64_t nowSeconds,
                      int64_t occurrenceDate = kNoTimestamp,
                      int64_t compromiseDate = kNoTimestamp,
                      const std::string& message = {});

    // Destroy: Compromised -> Destroyed Compromised(6); every other
    // non-terminal state -> Destroyed(5).
    static void destroy(KeyRecord& record, int64_t nowSeconds);

    // Pure date invariant used by the codec/service layer too.
    static void validateCompromiseDates(int64_t occurrenceDate, int64_t compromiseDate);
};

} // namespace kmip_guard
