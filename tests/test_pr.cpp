// SPDX-License-Identifier: MIT
//
// Zero-dependency unit tests for the SPC-4 persistent reservation engine.

#include "scsi/pr.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using scsi_pr::ITNexusId;
using scsi_pr::PersistentReservation;
using scsi_pr::PrAccess;
using scsi_pr::PrFullStatusEntry;
using scsi_pr::PrOutAction;
using scsi_pr::PrOutRequest;
using scsi_pr::PrReservationInfo;
using scsi_pr::PrStatus;
using scsi_pr::PrType;

int g_failures = 0;
int g_checks = 0;

void record_failure(const char* expression, const char* file, int line) {
    ++g_failures;
    std::printf("  FAIL %s:%d: %s\n", file, line, expression);
}

#define CHECK(condition)                                          \
    do {                                                          \
        ++g_checks;                                               \
        if (!(condition)) {                                       \
            record_failure(#condition, __FILE__, __LINE__);       \
        }                                                         \
    } while (0)

#define CHECK_EQ(actual, expected)                                          \
    do {                                                                    \
        ++g_checks;                                                         \
        auto check_value_ = (actual);                                       \
        auto check_expect_ = (expected);                                    \
        if (!(check_value_ == check_expect_)) {                             \
            ++g_failures;                                                   \
            std::printf("  FAIL %s:%d: %s != %s (got %d, want %d)\n",      \
                        __FILE__, __LINE__, #actual, #expected,             \
                        static_cast<int>(check_value_),                     \
                        static_cast<int>(check_expect_));                   \
        }                                                                   \
    } while (0)

ITNexusId nexus(uint64_t initiator, uint64_t target = 1) {
    return ITNexusId{initiator, target};
}

PrOutRequest make_request(PrOutAction action, uint64_t rk, uint64_t sark,
                          PrType type = PrType::WRITE_EXCLUSIVE) {
    PrOutRequest request;
    request.action = action;
    request.reservation_key = rk;
    request.service_action_key = sark;
    request.type = type;
    return request;
}

PrStatus register_key(PersistentReservation& pr, const ITNexusId& who,
                      uint64_t key) {
    return pr.pr_out(who,
                     make_request(PrOutAction::REGISTER, 0, key));
}

PrStatus reserve(PersistentReservation& pr, const ITNexusId& who,
                 PrType type) {
    return pr.pr_out(
        who, make_request(PrOutAction::RESERVE, 0, 0, type));
}

// ---------------------------------------------------------------------------
// REGISTER / REGISTER AND IGNORE EXISTING KEY state machine
// ---------------------------------------------------------------------------

void test_register_state_machine() {
    PersistentReservation pr;
    const ITNexusId a = nexus(10);
    const ITNexusId b = nexus(20);

    // Unregistered nexus: SARK = 0 is an illegal request.
    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 0, 0)),
             PrStatus::ILLEGAL_REQUEST);
    CHECK_EQ(pr.generation(), 0U);

    // Unregistered nexus: RK must be zero for plain REGISTER.
    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 9, 11)),
             PrStatus::RESERVATION_CONFLICT);
    CHECK_EQ(pr.generation(), 0U);

    CHECK_EQ(register_key(pr, a, 11), PrStatus::SUCCESS);
    CHECK(pr.is_registered(a));
    CHECK_EQ(pr.registered_key(a), 11U);
    CHECK_EQ(pr.generation(), 1U);

    // Reservation keys must be unique across registrants.
    CHECK_EQ(register_key(pr, b, 11), PrStatus::RESERVATION_CONFLICT);
    CHECK(!pr.is_registered(b));
    CHECK_EQ(pr.generation(), 1U);

    CHECK_EQ(register_key(pr, b, 22), PrStatus::SUCCESS);
    CHECK_EQ(pr.generation(), 2U);

    // Key replacement requires the matching current key in RK.
    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 99, 111)),
             PrStatus::RESERVATION_CONFLICT);
    CHECK_EQ(pr.registered_key(a), 11U);
    CHECK_EQ(pr.generation(), 2U);

    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 11, 111)),
             PrStatus::SUCCESS);
    CHECK_EQ(pr.registered_key(a), 111U);
    CHECK_EQ(pr.generation(), 3U);

    // Unregistration with a wrong RK is rejected.
    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 11, 0)),
             PrStatus::RESERVATION_CONFLICT);
    CHECK(pr.is_registered(a));
    CHECK_EQ(pr.generation(), 3U);

    // Unregistration with the matching RK succeeds and bumps generation.
    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 111, 0)),
             PrStatus::SUCCESS);
    CHECK(!pr.is_registered(a));
    CHECK_EQ(pr.generation(), 4U);
}

void test_register_ignore_existing_key() {
    PersistentReservation pr;
    const ITNexusId a = nexus(10);
    const ITNexusId b = nexus(20);
    const ITNexusId c = nexus(30);

    // REGISTER_IGNORE accepts a non-zero RK for a brand new nexus.
    CHECK_EQ(pr.pr_out(a,
                       make_request(
                           PrOutAction::REGISTER_AND_IGNORE_EXISTING_KEY,
                           0xDEAD, 11)),
             PrStatus::SUCCESS);
    CHECK_EQ(pr.generation(), 1U);

    // An unregistered nexus still cannot use SARK = 0 even with IGNORE.
    CHECK_EQ(pr.pr_out(c,
                       make_request(
                           PrOutAction::REGISTER_AND_IGNORE_EXISTING_KEY,
                           0xDEAD, 0)),
             PrStatus::ILLEGAL_REQUEST);
    CHECK_EQ(pr.generation(), 1U);

    // A wrong RK is bypassed when replacing the key.
    CHECK_EQ(pr.pr_out(a,
                       make_request(
                           PrOutAction::REGISTER_AND_IGNORE_EXISTING_KEY,
                           0xBAD, 33)),
             PrStatus::SUCCESS);
    CHECK_EQ(pr.registered_key(a), 33U);
    CHECK_EQ(pr.generation(), 2U);

    // IGNORE unregistration works without knowing the current key.
    CHECK_EQ(register_key(pr, b, 44), PrStatus::SUCCESS);
    CHECK_EQ(pr.generation(), 3U);
    CHECK_EQ(pr.pr_out(b,
                       make_request(
                           PrOutAction::REGISTER_AND_IGNORE_EXISTING_KEY,
                           0, 0)),
             PrStatus::SUCCESS);
    CHECK(!pr.is_registered(b));
    CHECK_EQ(pr.generation(), 4U);

    // Duplicate keys still conflict.
    CHECK_EQ(pr.pr_out(b,
                       make_request(
                           PrOutAction::REGISTER_AND_IGNORE_EXISTING_KEY,
                           0, 33)),
             PrStatus::RESERVATION_CONFLICT);
    CHECK_EQ(pr.generation(), 4U);
}

// ---------------------------------------------------------------------------
// RESERVE / RELEASE and holder unregistration semantics
// ---------------------------------------------------------------------------

void test_reserve_release_and_holder_unregister() {
    PersistentReservation pr;
    const ITNexusId a = nexus(10);
    const ITNexusId b = nexus(20);
    CHECK_EQ(register_key(pr, a, 11), PrStatus::SUCCESS);
    CHECK_EQ(register_key(pr, b, 22), PrStatus::SUCCESS);

    // Unregistered nexuses cannot reserve.
    CHECK_EQ(reserve(pr, nexus(30), PrType::WRITE_EXCLUSIVE),
             PrStatus::RESERVATION_CONFLICT);

    CHECK_EQ(reserve(pr, a, PrType::WRITE_EXCLUSIVE), PrStatus::SUCCESS);
    CHECK(pr.has_reservation());
    CHECK_EQ(pr.generation(), 2U);  // RESERVE must not bump generation

    // Another registrant cannot take over or release a single-holder resv.
    CHECK_EQ(reserve(pr, b, PrType::EXCLUSIVE_ACCESS),
             PrStatus::RESERVATION_CONFLICT);
    CHECK_EQ(pr.pr_out(b,
                       make_request(PrOutAction::RELEASE, 0, 0,
                                    PrType::WRITE_EXCLUSIVE)),
             PrStatus::RESERVATION_CONFLICT);

    // Type mismatch on RELEASE is a conflict.
    CHECK_EQ(pr.pr_out(a,
                       make_request(PrOutAction::RELEASE, 0, 0,
                                    PrType::EXCLUSIVE_ACCESS)),
             PrStatus::RESERVATION_CONFLICT);

    // Holder can change the reservation type without generation movement.
    CHECK_EQ(reserve(pr, a, PrType::EXCLUSIVE_ACCESS), PrStatus::SUCCESS);
    CHECK_EQ(pr.reservation().type, PrType::EXCLUSIVE_ACCESS);
    CHECK_EQ(pr.generation(), 2U);

    CHECK_EQ(pr.pr_out(a,
                       make_request(PrOutAction::RELEASE, 0, 0,
                                    PrType::EXCLUSIVE_ACCESS)),
             PrStatus::SUCCESS);
    CHECK(!pr.has_reservation());
    CHECK_EQ(pr.generation(), 2U);  // RELEASE must not bump generation

    // Holder unregistration auto-releases a single-holder reservation.
    CHECK_EQ(reserve(pr, a, PrType::WRITE_EXCLUSIVE), PrStatus::SUCCESS);
    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 11, 0)),
             PrStatus::SUCCESS);
    CHECK(!pr.has_reservation());
    CHECK(!pr.is_registered(a));
    CHECK_EQ(pr.generation(), 3U);

    // Non-holder unregistration leaves the reservation in place.
    CHECK_EQ(register_key(pr, a, 11), PrStatus::SUCCESS);
    CHECK_EQ(reserve(pr, a, PrType::WRITE_EXCLUSIVE), PrStatus::SUCCESS);
    CHECK_EQ(pr.pr_out(b, make_request(PrOutAction::REGISTER, 22, 0)),
             PrStatus::SUCCESS);
    CHECK(pr.has_reservation());
    CHECK_EQ(pr.registrant_count(), 1U);

    // A holder that replaces its key keeps the reservation; READ
    // RESERVATION reports the new key.
    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 11, 1111)),
             PrStatus::SUCCESS);
    PrReservationInfo holder_info = pr.reservation();
    CHECK(holder_info.reserved);
    CHECK_EQ(holder_info.holder_key, 1111U);
    CHECK_EQ(pr.check_access(a, PrAccess::WRITE), PrStatus::SUCCESS);

    // Obsolete type 2h is rejected as illegal.
    CHECK_EQ(pr.pr_out(a,
                       make_request(PrOutAction::RESERVE, 0, 0,
                                    static_cast<PrType>(0x02))),
             PrStatus::ILLEGAL_REQUEST);
}

void test_all_registrants_last_member() {
    PersistentReservation pr;
    const ITNexusId a = nexus(10);
    const ITNexusId b = nexus(20);
    CHECK_EQ(register_key(pr, a, 11), PrStatus::SUCCESS);
    CHECK_EQ(register_key(pr, b, 22), PrStatus::SUCCESS);

    // Any registrant may create an All Registrants reservation.
    CHECK_EQ(reserve(pr, b, PrType::WRITE_EXCLUSIVE_ALL_REG),
             PrStatus::SUCCESS);
    PrReservationInfo info = pr.reservation();
    CHECK(info.reserved);
    CHECK_EQ(info.holder_key, 0U);  // no single holder reported

    // Both registrants are co-holders and both can read/write.
    CHECK_EQ(pr.check_access(a, PrAccess::WRITE), PrStatus::SUCCESS);
    CHECK_EQ(pr.check_access(b, PrAccess::WRITE), PrStatus::SUCCESS);
    CHECK_EQ(pr.check_access(nexus(30), PrAccess::READ),
             PrStatus::RESERVATION_CONFLICT);

    // One member leaving does not release the reservation.
    CHECK_EQ(pr.pr_out(b, make_request(PrOutAction::REGISTER, 22, 0)),
             PrStatus::SUCCESS);
    CHECK(pr.has_reservation());
    CHECK_EQ(pr.registrant_count(), 1U);

    // The last member leaving releases it.
    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 11, 0)),
             PrStatus::SUCCESS);
    CHECK(!pr.has_reservation());
    CHECK_EQ(pr.registrant_count(), 0U);

    // Single-holder -> All Registrants conversion by the holder is allowed.
    CHECK_EQ(register_key(pr, a, 11), PrStatus::SUCCESS);
    CHECK_EQ(register_key(pr, b, 22), PrStatus::SUCCESS);
    CHECK_EQ(reserve(pr, a, PrType::WRITE_EXCLUSIVE), PrStatus::SUCCESS);
    CHECK_EQ(reserve(pr, a, PrType::EXCLUSIVE_ACCESS_ALL_REG),
             PrStatus::SUCCESS);
    CHECK(pr.has_reservation());
    CHECK_EQ(pr.reservation().type, PrType::EXCLUSIVE_ACCESS_ALL_REG);

    // Any registrant may release an All Registrants reservation.
    CHECK_EQ(pr.pr_out(b,
                       make_request(PrOutAction::RELEASE, 0, 0,
                                    PrType::EXCLUSIVE_ACCESS_ALL_REG)),
             PrStatus::SUCCESS);
    CHECK(!pr.has_reservation());
    CHECK_EQ(pr.registrant_count(), 2U);  // registrations survive

    // Re-reserving an AR reservation with a single-holder type conflicts.
    CHECK_EQ(reserve(pr, a, PrType::WRITE_EXCLUSIVE_ALL_REG),
             PrStatus::SUCCESS);
    CHECK_EQ(reserve(pr, a, PrType::WRITE_EXCLUSIVE),
             PrStatus::RESERVATION_CONFLICT);
}

// ---------------------------------------------------------------------------
// Full 6 types x 3 subjects x READ/WRITE matrix (SPC-4 Table 47)
// ---------------------------------------------------------------------------

void test_access_matrix() {
    struct Expectation {
        PrType type;
        PrStatus holder_read;
        PrStatus holder_write;
        PrStatus registrant_read;
        PrStatus registrant_write;
        PrStatus unregistered_read;
        PrStatus unregistered_write;
    };
    const PrStatus ok = PrStatus::SUCCESS;
    const PrStatus conflict = PrStatus::RESERVATION_CONFLICT;
    const Expectation table[] = {
        // 1h WE: holder R/W; everyone else read-only.
        {PrType::WRITE_EXCLUSIVE, ok, ok, ok, conflict, ok, conflict},
        // 3h EA: only the holder can do anything.
        {PrType::EXCLUSIVE_ACCESS, ok, ok, conflict, conflict, conflict,
         conflict},
        // 5h WERO: holder and registrants R/W; unregistered read-only.
        {PrType::WRITE_EXCLUSIVE_REG_ONLY, ok, ok, ok, ok, ok, conflict},
        // 6h EARO: holder and registrants R/W; unregistered denied both.
        {PrType::EXCLUSIVE_ACCESS_REG_ONLY, ok, ok, ok, ok, conflict,
         conflict},
        // 7h WEAR: every registrant is a co-holder; unregistered denied.
        {PrType::WRITE_EXCLUSIVE_ALL_REG, ok, ok, ok, ok, conflict,
         conflict},
        // 8h EAAR: same matrix as 7h.
        {PrType::EXCLUSIVE_ACCESS_ALL_REG, ok, ok, ok, ok, conflict,
         conflict},
    };

    const ITNexusId holder = nexus(10);
    const ITNexusId registrant = nexus(20);
    const ITNexusId outsider = nexus(30);

    for (const Expectation& expectation : table) {
        PersistentReservation pr;
        CHECK_EQ(register_key(pr, holder, 100), PrStatus::SUCCESS);
        CHECK_EQ(register_key(pr, registrant, 200), PrStatus::SUCCESS);
        CHECK_EQ(reserve(pr, holder, expectation.type), PrStatus::SUCCESS);

        CHECK_EQ(pr.check_access(holder, PrAccess::READ),
                 expectation.holder_read);
        CHECK_EQ(pr.check_access(holder, PrAccess::WRITE),
                 expectation.holder_write);
        CHECK_EQ(pr.check_access(registrant, PrAccess::READ),
                 expectation.registrant_read);
        CHECK_EQ(pr.check_access(registrant, PrAccess::WRITE),
                 expectation.registrant_write);
        CHECK_EQ(pr.check_access(outsider, PrAccess::READ),
                 expectation.unregistered_read);
        CHECK_EQ(pr.check_access(outsider, PrAccess::WRITE),
                 expectation.unregistered_write);
    }

    // Without a reservation every nexus has unrestricted access.
    PersistentReservation empty;
    CHECK_EQ(empty.check_access(outsider, PrAccess::WRITE),
             PrStatus::SUCCESS);
}

// ---------------------------------------------------------------------------
// PREEMPT / PREEMPT AND ABORT split-brain fencing
// ---------------------------------------------------------------------------

void test_preempt_ownership_transfer() {
    PersistentReservation pr;
    const ITNexusId old_holder = nexus(10);
    const ITNexusId challenger = nexus(20);
    const ITNexusId bystander = nexus(30);

    CHECK_EQ(register_key(pr, old_holder, 100), PrStatus::SUCCESS);
    CHECK_EQ(register_key(pr, challenger, 200), PrStatus::SUCCESS);
    CHECK_EQ(register_key(pr, bystander, 300), PrStatus::SUCCESS);
    CHECK_EQ(reserve(pr, old_holder, PrType::EXCLUSIVE_ACCESS),
             PrStatus::SUCCESS);

    const uint32_t gen_before = pr.generation();

    // Unregistered nexuses cannot preempt.
    CHECK_EQ(pr.pr_out(nexus(40),
                       make_request(PrOutAction::PREEMPT, 0, 100,
                                    PrType::EXCLUSIVE_ACCESS)),
             PrStatus::RESERVATION_CONFLICT);

    // An unknown SARK matches no registrant and conflicts.
    CHECK_EQ(pr.pr_out(challenger,
                       make_request(PrOutAction::PREEMPT, 200, 999,
                                    PrType::EXCLUSIVE_ACCESS)),
             PrStatus::RESERVATION_CONFLICT);

    // A nexus cannot preempt its own key.
    CHECK_EQ(pr.pr_out(challenger,
                       make_request(PrOutAction::PREEMPT, 200, 200,
                                    PrType::EXCLUSIVE_ACCESS)),
             PrStatus::RESERVATION_CONFLICT);

    // Successful preempt removes the holder and atomically transfers the
    // reservation (type included) to the challenger.
    CHECK_EQ(pr.pr_out(challenger,
                       make_request(PrOutAction::PREEMPT, 200, 100,
                                    PrType::WRITE_EXCLUSIVE)),
             PrStatus::SUCCESS);
    CHECK(!pr.is_registered(old_holder));
    CHECK(pr.is_registered(challenger));
    CHECK(pr.is_registered(bystander));
    CHECK(pr.has_reservation());
    CHECK_EQ(pr.reservation().type, PrType::WRITE_EXCLUSIVE);
    CHECK_EQ(pr.reservation().holder_key, 200U);
    CHECK_EQ(pr.generation(), gen_before + 1U);

    // Old holder is now fenced off; challenger has full access.
    CHECK_EQ(pr.check_access(old_holder, PrAccess::WRITE),
             PrStatus::RESERVATION_CONFLICT);
    CHECK_EQ(pr.check_access(challenger, PrAccess::WRITE),
             PrStatus::SUCCESS);

    // Preempting a non-holder registrant must not move the reservation.
    PersistentReservation guarded;
    const ITNexusId owner = nexus(1);
    const ITNexusId peer = nexus(2);
    const ITNexusId evictor = nexus(3);
    CHECK_EQ(register_key(guarded, owner, 10), PrStatus::SUCCESS);
    CHECK_EQ(register_key(guarded, peer, 20), PrStatus::SUCCESS);
    CHECK_EQ(register_key(guarded, evictor, 30), PrStatus::SUCCESS);
    CHECK_EQ(reserve(guarded, owner, PrType::WRITE_EXCLUSIVE_REG_ONLY),
             PrStatus::SUCCESS);
    CHECK_EQ(guarded.pr_out(
                 evictor,
                 make_request(PrOutAction::PREEMPT, 30, 20,
                              PrType::WRITE_EXCLUSIVE_REG_ONLY)),
             PrStatus::SUCCESS);
    CHECK(!guarded.is_registered(peer));
    CHECK(guarded.has_reservation());
    CHECK_EQ(guarded.reservation().holder_key, 10U);
    CHECK_EQ(guarded.reservation().type,
             PrType::WRITE_EXCLUSIVE_REG_ONLY);
    CHECK_EQ(guarded.check_access(owner, PrAccess::WRITE),
             PrStatus::SUCCESS);
}

void test_preempt_and_abort_tasks() {
    PersistentReservation pr;
    const ITNexusId victim = nexus(10);
    const ITNexusId survivor = nexus(20);

    CHECK_EQ(register_key(pr, victim, 100), PrStatus::SUCCESS);
    CHECK_EQ(register_key(pr, survivor, 200), PrStatus::SUCCESS);
    CHECK_EQ(reserve(pr, victim, PrType::WRITE_EXCLUSIVE),
             PrStatus::SUCCESS);

    pr.task_begin(victim, 1);
    pr.task_begin(victim, 2);
    pr.task_begin(survivor, 7);

    // Plain PREEMPT does not abort in-flight tasks.
    PersistentReservation plain;
    CHECK_EQ(register_key(plain, victim, 100), PrStatus::SUCCESS);
    CHECK_EQ(register_key(plain, survivor, 200), PrStatus::SUCCESS);
    CHECK_EQ(reserve(plain, victim, PrType::WRITE_EXCLUSIVE),
             PrStatus::SUCCESS);
    plain.task_begin(victim, 99);
    CHECK_EQ(plain.pr_out(survivor,
                          make_request(PrOutAction::PREEMPT, 200, 100,
                                       PrType::WRITE_EXCLUSIVE)),
             PrStatus::SUCCESS);
    CHECK(!plain.task_aborted(victim, 99));

    CHECK_EQ(pr.pr_out(survivor,
                       make_request(
                           PrOutAction::PREEMPT_AND_ABORT, 200, 100,
                           PrType::WRITE_EXCLUSIVE)),
             PrStatus::SUCCESS);

    CHECK(pr.task_aborted(victim, 1));
    CHECK(pr.task_aborted(victim, 2));
    CHECK(!pr.task_aborted(survivor, 7));

    std::vector<scsi_pr::TaskTag> aborted = pr.take_aborted_tasks();
    CHECK_EQ(aborted.size(), 2U);
    CHECK(pr.take_aborted_tasks().empty());

    // task_end cleans up bookkeeping after the target completes the abort.
    pr.task_end(victim, 1);
    pr.task_end(victim, 2);
    CHECK(!pr.task_aborted(victim, 1));
    pr.task_end(survivor, 7);
}

void test_preempt_all_registrants_sark_zero() {
    PersistentReservation pr;
    const ITNexusId winner = nexus(10);
    const ITNexusId node_b = nexus(20);
    const ITNexusId node_c = nexus(30);

    CHECK_EQ(register_key(pr, winner, 100), PrStatus::SUCCESS);
    CHECK_EQ(register_key(pr, node_b, 200), PrStatus::SUCCESS);
    CHECK_EQ(register_key(pr, node_c, 300), PrStatus::SUCCESS);
    CHECK_EQ(reserve(pr, winner,
                     PrType::EXCLUSIVE_ACCESS_ALL_REG),
             PrStatus::SUCCESS);

    pr.task_begin(node_b, 5);
    pr.task_begin(node_c, 6);

    // SARK = 0 against a non-AR reservation is a conflict.
    PersistentReservation single;
    CHECK_EQ(register_key(single, winner, 100), PrStatus::SUCCESS);
    CHECK_EQ(register_key(single, node_b, 200), PrStatus::SUCCESS);
    CHECK_EQ(reserve(single, winner, PrType::EXCLUSIVE_ACCESS),
             PrStatus::SUCCESS);
    CHECK_EQ(single.pr_out(winner,
                           make_request(
                               PrOutAction::PREEMPT_AND_ABORT, 100, 0,
                               PrType::EXCLUSIVE_ACCESS)),
             PrStatus::RESERVATION_CONFLICT);

    // SARK = 0 removes every other registrant but keeps the AR reservation.
    const uint32_t gen_before = pr.generation();
    CHECK_EQ(pr.pr_out(winner,
                       make_request(
                           PrOutAction::PREEMPT_AND_ABORT, 100, 0,
                           PrType::EXCLUSIVE_ACCESS_ALL_REG)),
             PrStatus::SUCCESS);
    CHECK(!pr.is_registered(node_b));
    CHECK(!pr.is_registered(node_c));
    CHECK(pr.is_registered(winner));
    CHECK(pr.has_reservation());
    CHECK_EQ(pr.registrant_count(), 1U);
    CHECK_EQ(pr.generation(), gen_before + 1U);
    CHECK(pr.task_aborted(node_b, 5));
    CHECK(pr.task_aborted(node_c, 6));

    // The last surviving registrant unregistering releases the reservation.
    CHECK_EQ(pr.pr_out(winner,
                       make_request(PrOutAction::REGISTER, 100, 0)),
             PrStatus::SUCCESS);
    CHECK(!pr.has_reservation());
}

// ---------------------------------------------------------------------------
// PRgeneration accounting
// ---------------------------------------------------------------------------

void test_generation_rules() {
    PersistentReservation pr;
    const ITNexusId a = nexus(10);
    const ITNexusId b = nexus(20);

    CHECK_EQ(pr.generation(), 0U);
    CHECK_EQ(register_key(pr, a, 11), PrStatus::SUCCESS);
    CHECK_EQ(pr.generation(), 1U);
    CHECK_EQ(register_key(pr, b, 22), PrStatus::SUCCESS);
    CHECK_EQ(pr.generation(), 2U);

    // Failed registration attempts never move the generation.
    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 1, 0)),
             PrStatus::RESERVATION_CONFLICT);
    CHECK_EQ(register_key(pr, nexus(30), 22),
             PrStatus::RESERVATION_CONFLICT);
    CHECK_EQ(pr.generation(), 2U);

    // RESERVE / RELEASE never move the generation.
    CHECK_EQ(reserve(pr, a, PrType::WRITE_EXCLUSIVE), PrStatus::SUCCESS);
    CHECK_EQ(pr.generation(), 2U);
    CHECK_EQ(pr.pr_out(a,
                       make_request(PrOutAction::RELEASE, 0, 0,
                                    PrType::WRITE_EXCLUSIVE)),
             PrStatus::SUCCESS);
    CHECK_EQ(pr.generation(), 2U);

    // Key replacement and unregistration each bump exactly once.
    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 11, 111)),
             PrStatus::SUCCESS);
    CHECK_EQ(pr.generation(), 3U);
    CHECK_EQ(pr.pr_out(a, make_request(PrOutAction::REGISTER, 111, 0)),
             PrStatus::SUCCESS);
    CHECK_EQ(pr.generation(), 4U);

    // CLEAR bumps once and resets both the table and the reservation.
    CHECK_EQ(reserve(pr, b, PrType::EXCLUSIVE_ACCESS), PrStatus::SUCCESS);
    CHECK_EQ(pr.pr_out(b, make_request(PrOutAction::CLEAR, 22, 0)),
             PrStatus::SUCCESS);
    CHECK_EQ(pr.generation(), 5U);
    CHECK_EQ(pr.registrant_count(), 0U);
    CHECK(!pr.has_reservation());

    // CLEAR from an unregistered nexus is rejected, no generation move.
    CHECK_EQ(pr.pr_out(nexus(40),
                       make_request(PrOutAction::CLEAR, 0, 0)),
             PrStatus::RESERVATION_CONFLICT);
    CHECK_EQ(pr.generation(), 5U);
}

// ---------------------------------------------------------------------------
// PR-IN snapshots and wire format helpers
// ---------------------------------------------------------------------------

void test_pr_in_and_wire_format() {
    PersistentReservation pr;
    const ITNexusId a = nexus(10);
    const ITNexusId b = nexus(20);
    CHECK_EQ(register_key(pr, a, 0x1122334455667788ULL),
             PrStatus::SUCCESS);
    CHECK_EQ(register_key(pr, b, 0xAABBCCDDEEFF0011ULL),
             PrStatus::SUCCESS);
    CHECK_EQ(reserve(pr, a, PrType::EXCLUSIVE_ACCESS_REG_ONLY),
             PrStatus::SUCCESS);

    uint32_t generation = 0;
    std::vector<uint64_t> keys;
    CHECK_EQ(pr.read_keys(a, &generation, &keys), PrStatus::SUCCESS);
    CHECK_EQ(generation, 2U);
    CHECK_EQ(keys.size(), 2U);

    PrReservationInfo info;
    CHECK_EQ(pr.read_reservation(b, &generation, &info),
             PrStatus::SUCCESS);
    CHECK(info.reserved);
    CHECK_EQ(info.type, PrType::EXCLUSIVE_ACCESS_REG_ONLY);
    CHECK_EQ(info.holder_key, 0x1122334455667788ULL);

    std::vector<PrFullStatusEntry> entries;
    CHECK_EQ(pr.read_full_status(a, &generation, &entries),
             PrStatus::SUCCESS);
    CHECK_EQ(entries.size(), 2U);
    int holder_flags = 0;
    for (const PrFullStatusEntry& entry : entries) {
        if (entry.reservation_holder) {
            ++holder_flags;
            CHECK_EQ(entry.reservation_key, 0x1122334455667788ULL);
        }
    }
    CHECK_EQ(holder_flags, 1);

    // READ KEYS: 8-byte header followed by 8 bytes per key.
    std::vector<uint8_t> keys_wire =
        scsi_pr::encode_read_keys(generation, keys);
    CHECK_EQ(keys_wire.size(),
             scsi_pr::PR_IN_HEADER_SIZE +
                 2U * scsi_pr::PR_KEY_DESCRIPTOR_SIZE);
    CHECK_EQ(keys_wire[7], 0x02);  // generation 2, big-endian low byte

    // Registration table order is unspecified; decode both key descriptors
    // and compare against the snapshot as a set.
    std::vector<uint64_t> decoded_keys;
    for (size_t descriptor = 0; descriptor < keys.size(); ++descriptor) {
        uint64_t key = 0;
        for (size_t byte = 0; byte < 8U; ++byte) {
            key = (key << 8U) |
                  keys_wire[scsi_pr::PR_IN_HEADER_SIZE +
                            descriptor * scsi_pr::PR_KEY_DESCRIPTOR_SIZE +
                            byte];
        }
        decoded_keys.push_back(key);
    }
    for (uint64_t key : keys) {
        CHECK(std::find(decoded_keys.begin(), decoded_keys.end(), key) !=
              decoded_keys.end());
    }

    // READ RESERVATION carries the type nibble in byte 16.
    std::vector<uint8_t> resv_wire =
        scsi_pr::encode_read_reservation(generation, info);
    CHECK_EQ(resv_wire.size(), scsi_pr::PR_READ_RESERVATION_SIZE);
    CHECK_EQ(resv_wire[16],
             static_cast<uint8_t>(PrType::EXCLUSIVE_ACCESS_REG_ONLY));

    // READ FULL STATUS uses 16-byte descriptors.
    std::vector<uint8_t> full_wire =
        scsi_pr::encode_read_full_status(generation, entries);
    CHECK_EQ(full_wire.size(),
             scsi_pr::PR_IN_HEADER_SIZE +
                 2U * scsi_pr::PR_FULL_STATUS_DESCRIPTOR_SIZE);

    // All Registrants reservations report a zero holder key.
    CHECK_EQ(pr.pr_out(a,
                       make_request(PrOutAction::RELEASE, 0, 0,
                                    PrType::EXCLUSIVE_ACCESS_REG_ONLY)),
             PrStatus::SUCCESS);
    CHECK_EQ(reserve(pr, a, PrType::WRITE_EXCLUSIVE_ALL_REG),
             PrStatus::SUCCESS);
    CHECK_EQ(pr.read_reservation(a, &generation, &info),
             PrStatus::SUCCESS);
    CHECK(info.reserved);
    CHECK_EQ(info.holder_key, 0U);

    // No reservation -> zeroed 24-byte READ RESERVATION payload.
    PersistentReservation idle;
    CHECK_EQ(idle.read_reservation(a, &generation, &info),
             PrStatus::SUCCESS);
    CHECK(!info.reserved);
    std::vector<uint8_t> idle_wire =
        scsi_pr::encode_read_reservation(generation, info);
    bool all_zero_data = true;
    for (size_t i = 4; i < idle_wire.size(); ++i) {
        if (idle_wire[i] != 0) {
            all_zero_data = false;
        }
    }
    CHECK(all_zero_data);
}

void test_cdb_and_parameter_codec() {
    uint8_t cdb[16] = {};
    scsi_pr::build_pr_out_cdb(cdb, PrOutAction::PREEMPT_AND_ABORT,
                              PrType::WRITE_EXCLUSIVE_ALL_REG);
    CHECK_EQ(cdb[0], 0x5F);
    CHECK_EQ(cdb[7],
             static_cast<uint8_t>(PrOutAction::PREEMPT_AND_ABORT));
    CHECK_EQ(cdb[14],
             static_cast<uint8_t>(PrType::WRITE_EXCLUSIVE_ALL_REG));

    PrOutAction action;
    PrType type;
    CHECK(scsi_pr::parse_pr_out_cdb(cdb, &action, &type));
    CHECK_EQ(action, PrOutAction::PREEMPT_AND_ABORT);
    CHECK_EQ(type, PrType::WRITE_EXCLUSIVE_ALL_REG);

    uint8_t in_cdb[16] = {};
    scsi_pr::build_pr_in_cdb(in_cdb,
                             scsi_pr::PrInAction::READ_FULL_STATUS, 512);
    CHECK_EQ(in_cdb[0], 0x5E);
    scsi_pr::PrInAction in_action;
    CHECK(scsi_pr::parse_pr_in_cdb(in_cdb, &in_action));
    CHECK_EQ(in_action, scsi_pr::PrInAction::READ_FULL_STATUS);

    // PR-OUT parameter block round trip (24 bytes, big-endian keys).
    uint8_t params[scsi_pr::PR_OUT_PARAM_SIZE] = {};
    for (int i = 0; i < 8; ++i) {
        params[i] = static_cast<uint8_t>(0x10 + i);       // RK
        params[8 + i] = static_cast<uint8_t>(0xA0 + i);   // SARK
    }
    params[20] = 0x07;  // APTPL | ALL_TG_PT | SPEC_I_PT
    PrOutRequest request;
    CHECK(scsi_pr::decode_pr_out_parameter(
        params, scsi_pr::PR_OUT_PARAM_SIZE,
        PrOutAction::REGISTER, PrType::EXCLUSIVE_ACCESS, &request));
    CHECK_EQ(request.reservation_key, 0x1011121314151617ULL);
    CHECK_EQ(request.service_action_key, 0xA0A1A2A3A4A5A6A7ULL);
    CHECK(request.aptpl);
    CHECK(request.all_tg_pt);
    CHECK(request.spec_i_pt);

    // Truncated buffers and wrong opcodes are rejected.
    CHECK(!scsi_pr::decode_pr_out_parameter(
        params, 7, PrOutAction::REGISTER, PrType::EXCLUSIVE_ACCESS,
        &request));
    uint8_t bad_cdb[16] = {};
    bad_cdb[0] = 0x00;
    CHECK(!scsi_pr::parse_pr_out_cdb(bad_cdb, &action, &type));

    // Status / sense mapping.
    CHECK_EQ(scsi_pr::to_scsi_status(PrStatus::SUCCESS), 0x00);
    CHECK_EQ(scsi_pr::to_scsi_status(PrStatus::RESERVATION_CONFLICT),
             0x18);
    CHECK_EQ(scsi_pr::to_scsi_status(PrStatus::ILLEGAL_REQUEST), 0x05);
    CHECK_EQ(scsi_pr::to_sense_key(PrStatus::ILLEGAL_REQUEST), 0x05);
    CHECK_EQ(scsi_pr::to_additional_sense_code(
                 PrStatus::ILLEGAL_REQUEST),
             0x2600);
    CHECK_EQ(scsi_pr::to_sense_key(PrStatus::RESERVATION_CONFLICT), 0x00);
}

}  // namespace

int main() {
    test_register_state_machine();
    test_register_ignore_existing_key();
    test_reserve_release_and_holder_unregister();
    test_all_registrants_last_member();
    test_access_matrix();
    test_preempt_ownership_transfer();
    test_preempt_and_abort_tasks();
    test_preempt_all_registrants_sark_zero();
    test_generation_rules();
    test_pr_in_and_wire_format();
    test_cdb_and_parameter_codec();

    if (g_failures == 0) {
        std::printf("PASS: %d checks\n", g_checks);
        return 0;
    }
    std::printf("FAIL: %d/%d checks failed\n", g_failures, g_checks);
    return 1;
}
