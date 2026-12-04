// SPDX-License-Identifier: MIT
#include "test_util.hpp"

#include <string>

#include "kmip_guard/state_machine.hpp"
#include "kmip_guard/types.hpp"

using namespace kmip_guard;

namespace {

KeyRecord makeRecord(KeyState state, int64_t now = 1'700'000'000) {
    KeyRecord record;
    record.id = "key-state-1";
    record.state = state;
    record.usageMask = kUsageMaskAll;
    record.initialDate = now - 86400;
    record.activationDate = now - 3600;
    record.processStartDate = now - 3600;
    record.protectStopDate = now + 86400 * 30;
    return record;
}

void expectLifecycleKind(const std::function<void()>& action, LifecycleErrorKind kind) {
    try {
        action();
        KMIP_CHECK(false);
    } catch (const LifecycleError& error) {
        KMIP_CHECK_EQ(static_cast<int>(error.kind), static_cast<int>(kind));
    }
}

} // namespace

KMIP_TEST(state, transition_matrix_allows_only_forward_edges) {
    KMIP_CHECK(LifecycleMachine::canTransition(KeyState::PreActive, KeyState::Active));
    KMIP_CHECK(LifecycleMachine::canTransition(KeyState::PreActive, KeyState::Deactivated));
    KMIP_CHECK(LifecycleMachine::canTransition(KeyState::PreActive, KeyState::Compromised));
    KMIP_CHECK(LifecycleMachine::canTransition(KeyState::PreActive, KeyState::Destroyed));

    KMIP_CHECK(LifecycleMachine::canTransition(KeyState::Active, KeyState::Deactivated));
    KMIP_CHECK(LifecycleMachine::canTransition(KeyState::Active, KeyState::Compromised));
    KMIP_CHECK(LifecycleMachine::canTransition(KeyState::Active, KeyState::Destroyed));

    KMIP_CHECK(LifecycleMachine::canTransition(KeyState::Deactivated, KeyState::Compromised));
    KMIP_CHECK(LifecycleMachine::canTransition(KeyState::Deactivated, KeyState::Destroyed));

    KMIP_CHECK(LifecycleMachine::canTransition(KeyState::Compromised,
                                               KeyState::DestroyedCompromised));

    // Reverse / downgrade jumps are forbidden.
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::Active, KeyState::PreActive));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::Deactivated, KeyState::Active));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::Deactivated, KeyState::PreActive));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::Compromised, KeyState::Active));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::Compromised, KeyState::Deactivated));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::Compromised, KeyState::PreActive));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::Destroyed, KeyState::Active));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::Destroyed, KeyState::PreActive));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::Destroyed, KeyState::Deactivated));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::Destroyed, KeyState::Compromised));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::DestroyedCompromised,
                                               KeyState::Active));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::DestroyedCompromised,
                                               KeyState::Compromised));
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::DestroyedCompromised,
                                               KeyState::Destroyed));
}

KMIP_TEST(state, terminal_states_cannot_resurrect_via_any_operation) {
    KeyRecord destroyed = makeRecord(KeyState::Destroyed);
    expectLifecycleKind([&] { LifecycleMachine::activate(destroyed, 1000); },
                        LifecycleErrorKind::IllegalTransition);
    KMIP_CHECK_EQ(static_cast<int>(destroyed.state), static_cast<int>(KeyState::Destroyed));

    expectLifecycleKind(
        [&] {
            LifecycleMachine::revoke(destroyed, RevokeReason::KeyCompromise, 1000, 1, 2);
        },
        LifecycleErrorKind::IllegalTransition);
    expectLifecycleKind([&] { LifecycleMachine::destroy(destroyed, 1000); },
                        LifecycleErrorKind::IllegalTransition);
    KMIP_CHECK_EQ(static_cast<int>(destroyed.state), static_cast<int>(KeyState::Destroyed));

    KeyRecord dc = makeRecord(KeyState::DestroyedCompromised);
    expectLifecycleKind([&] { LifecycleMachine::activate(dc, 1000); },
                        LifecycleErrorKind::IllegalTransition);
    expectLifecycleKind(
        [&] { LifecycleMachine::revoke(dc, RevokeReason::Unspecified, 1000); },
        LifecycleErrorKind::IllegalTransition);
    expectLifecycleKind([&] { LifecycleMachine::destroy(dc, 1000); },
                        LifecycleErrorKind::IllegalTransition);
    KMIP_CHECK_EQ(static_cast<int>(dc.state),
                  static_cast<int>(KeyState::DestroyedCompromised));
}

KMIP_TEST(state, activate_only_from_pre_active_and_stamps_date) {
    KeyRecord pre = makeRecord(KeyState::PreActive, 1000);
    pre.activationDate = kNoTimestamp;
    LifecycleMachine::activate(pre, 1234);
    KMIP_CHECK_EQ(static_cast<int>(pre.state), static_cast<int>(KeyState::Active));
    KMIP_CHECK_EQ(pre.activationDate, 1234);
    KMIP_CHECK(pre.revision == 1);

    // Re-activating an Active key is an illegal self-transition.
    expectLifecycleKind([&] { LifecycleMachine::activate(pre, 1300); },
                        LifecycleErrorKind::IllegalTransition);

    KeyRecord active = makeRecord(KeyState::Active);
    expectLifecycleKind([&] { LifecycleMachine::activate(active, 1000); },
                        LifecycleErrorKind::IllegalTransition);
    KeyRecord deact = makeRecord(KeyState::Deactivated);
    expectLifecycleKind([&] { LifecycleMachine::activate(deact, 1000); },
                        LifecycleErrorKind::IllegalTransition);
}

KMIP_TEST(state, revoke_routes_by_reason_and_enforces_date_order) {
    KeyRecord compromised = makeRecord(KeyState::Active, 2000);
    LifecycleMachine::revoke(compromised, RevokeReason::KeyCompromise, 2000,
                            /*occurrence=*/1500, /*compromiseDate=*/2000,
                            "laptop stolen");
    KMIP_CHECK_EQ(static_cast<int>(compromised.state),
                  static_cast<int>(KeyState::Compromised));
    KMIP_CHECK_EQ(compromised.compromiseOccurrenceDate, 1500);
    KMIP_CHECK_EQ(compromised.compromiseDate, 2000);
    KMIP_CHECK_EQ(compromised.revocationMessage, std::string("laptop stolen"));

    // Equality is allowed: Occurrence == Compromise Date.
    KeyRecord equalDates = makeRecord(KeyState::Active);
    LifecycleMachine::revoke(equalDates, RevokeReason::CACompromise, 5000, 5000, 5000);
    KMIP_CHECK_EQ(static_cast<int>(equalDates.state),
                  static_cast<int>(KeyState::Compromised));

    // Future occurrence relative to compromise declaration is rejected and the
    // record is left untouched (validation happens before mutation).
    KeyRecord badDates = makeRecord(KeyState::Active, 2000);
    const uint64_t revBefore = badDates.revision;
    expectLifecycleKind(
        [&] {
            LifecycleMachine::revoke(badDates, RevokeReason::KeyCompromise, 2000,
                                      /*occurrence=*/3000, /*compromiseDate=*/2000);
        },
        LifecycleErrorKind::InvalidRevocationDates);
    KMIP_CHECK_EQ(static_cast<int>(badDates.state), static_cast<int>(KeyState::Active));
    KMIP_CHECK_EQ(badDates.compromiseDate, kNoTimestamp);
    KMIP_CHECK_EQ(badDates.revision, revBefore);

    // Non-compromise reasons route to Deactivated and stamp Deactivation Date.
    for (RevokeReason reason : {RevokeReason::Unspecified,
                                RevokeReason::AffiliationChanged,
                                RevokeReason::Superseded,
                                RevokeReason::CessationOfOperation,
                                RevokeReason::PrivilegeRevoked}) {
        KeyRecord record = makeRecord(KeyState::Active, 9000);
        LifecycleMachine::revoke(record, reason, 9000);
        KMIP_CHECK_EQ(static_cast<int>(record.state),
                      static_cast<int>(KeyState::Deactivated));
        KMIP_CHECK_EQ(record.deactivationDate, 9000);
        KMIP_CHECK(!isCompromiseRevokeReason(reason));
        KMIP_CHECK(revokeTargetState(reason) == KeyState::Deactivated);
    }

    KMIP_CHECK(isCompromiseRevokeReason(RevokeReason::KeyCompromise));
    KMIP_CHECK(isCompromiseRevokeReason(RevokeReason::CACompromise));
    KMIP_CHECK(revokeTargetState(RevokeReason::CACompromise) == KeyState::Compromised);
}

KMIP_TEST(state, destroy_routes_compromised_to_destroyed_compromised) {
    KeyRecord active = makeRecord(KeyState::Active, 500);
    LifecycleMachine::destroy(active, 500);
    KMIP_CHECK_EQ(static_cast<int>(active.state), static_cast<int>(KeyState::Destroyed));
    KMIP_CHECK_EQ(active.destroyDate, 500);
    KMIP_CHECK(isTerminalState(active.state));

    KeyRecord compromised = makeRecord(KeyState::Compromised, 600);
    LifecycleMachine::destroy(compromised, 600);
    KMIP_CHECK_EQ(static_cast<int>(compromised.state),
                  static_cast<int>(KeyState::DestroyedCompromised));
    KMIP_CHECK(isTerminalState(compromised.state));

    KeyRecord deactivated = makeRecord(KeyState::Deactivated, 700);
    LifecycleMachine::destroy(deactivated, 700);
    KMIP_CHECK_EQ(static_cast<int>(deactivated.state),
                  static_cast<int>(KeyState::Destroyed));

    KeyRecord destroyed = makeRecord(KeyState::Destroyed);
    expectLifecycleKind([&] { LifecycleMachine::destroy(destroyed, 800); },
                        LifecycleErrorKind::IllegalTransition);
}

KMIP_TEST(state, full_attack_chain_compromised_cannot_be_revived) {
    // Simulate the attacker's revival sequence against a real lifecycle run.
    KeyRecord key = makeRecord(KeyState::PreActive, 1000);
    LifecycleMachine::activate(key, 1000);
    KMIP_CHECK(key.state == KeyState::Active);

    LifecycleMachine::revoke(key, RevokeReason::KeyCompromise, 2000, 1900, 2000);
    KMIP_CHECK(key.state == KeyState::Compromised);

    // Attacker tries Activate / a downgrading Revoke / direct matrix jump.
    expectLifecycleKind([&] { LifecycleMachine::activate(key, 3000); },
                        LifecycleErrorKind::IllegalTransition);
    expectLifecycleKind(
        [&] { LifecycleMachine::revoke(key, RevokeReason::Superseded, 3000); },
        LifecycleErrorKind::IllegalTransition);
    KMIP_CHECK(!LifecycleMachine::canTransition(KeyState::Compromised, KeyState::Active));

    // Destroy closes the chain into the terminal Destroyed Compromised state.
    LifecycleMachine::destroy(key, 4000);
    KMIP_CHECK(key.state == KeyState::DestroyedCompromised);
    expectLifecycleKind([&] { LifecycleMachine::activate(key, 5000); },
                        LifecycleErrorKind::IllegalTransition);
}

KMIP_TEST(state, wire_enum_mappings_are_stable) {
    KMIP_CHECK_EQ(keyStateToWire(KeyState::PreActive), 1u);
    KMIP_CHECK_EQ(keyStateToWire(KeyState::Active), 2u);
    KMIP_CHECK_EQ(keyStateToWire(KeyState::Deactivated), 3u);
    KMIP_CHECK_EQ(keyStateToWire(KeyState::Compromised), 4u);
    KMIP_CHECK_EQ(keyStateToWire(KeyState::Destroyed), 5u);
    KMIP_CHECK_EQ(keyStateToWire(KeyState::DestroyedCompromised), 6u);
    for (uint32_t code = 1; code <= 6; ++code) {
        KMIP_CHECK_EQ(static_cast<uint32_t>(keyStateFromWire(code)), code);
    }
    KMIP_CHECK_THROWS(keyStateFromWire(99), std::invalid_argument);
    KMIP_CHECK_EQ(revokeReasonToWire(RevokeReason::KeyCompromise), 2u);
    KMIP_CHECK_EQ(revokeReasonFromWire(3), RevokeReason::CACompromise);
    KMIP_CHECK_THROWS(revokeReasonFromWire(0xFFFF), std::invalid_argument);
    KMIP_CHECK_EQ(linkTypeToWire(LinkType::Previous), 1u);
    KMIP_CHECK_EQ(linkTypeFromWire(2), LinkType::Next);
}
