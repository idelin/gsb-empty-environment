#include "persistent_reservations.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

using spc4::CommandClass;
using spc4::ITNexus;
using spc4::PersistentReservations;
using spc4::PrOutRequest;
using spc4::PrOutResult;
using spc4::ReservationKey;
using spc4::ReservationType;
using spc4::ServiceAction;
using spc4::Status;
using spc4::UnitAttention;

constexpr ReservationKey KEY_A = 0x1111222233334444ULL;
constexpr ReservationKey KEY_B = 0x5555666677778888ULL;
constexpr ReservationKey KEY_C = 0x9999AAAABBBBCCCCULL;
constexpr ReservationKey KEY_D = 0xDDDDEEEEFFFF0000ULL;

constexpr ITNexus NEXUS_A{1U, 100U};
constexpr ITNexus NEXUS_B{2U, 100U};
constexpr ITNexus NEXUS_C{3U, 100U};
constexpr ITNexus NEXUS_D{4U, 100U};
constexpr ITNexus NEXUS_U{10U, 100U};

int failures = 0;

void check(bool condition, const char* expression, const char* test_name, int line) {
    if (!condition) {
        ++failures;
        std::cerr << test_name << ':' << line << ": check failed: " << expression
                  << '\n';
    }
}

#define CHECK(expression) check((expression), #expression, __func__, __LINE__)

bool good(const PrOutResult& result) {
    return result.status == Status::Good;
}

bool conflict(const PrOutResult& result) {
    return result.status == Status::ReservationConflict;
}

void check_data_access(const PersistentReservations& manager, const ITNexus& nexus,
                       bool read_allowed, bool write_allowed) {
    const Status read_status = manager.check_access(nexus, CommandClass::Read);
    const Status write_status = manager.check_access(nexus, CommandClass::Write);
    const Status unmap_status = manager.check_access(nexus, CommandClass::Unmap);
    if (read_status != (read_allowed ? Status::Good : Status::ReservationConflict) ||
        write_status !=
            (write_allowed ? Status::Good : Status::ReservationConflict) ||
        unmap_status !=
            (write_allowed ? Status::Good : Status::ReservationConflict)) {
        std::cerr << "access mismatch for nexus " << nexus.initiator_port << ':'
                  << nexus.target_port << " expected read=" << read_allowed
                  << " write=" << write_allowed << " got read="
                  << static_cast<int>(read_status) << " write="
                  << static_cast<int>(write_status) << " unmap="
                  << static_cast<int>(unmap_status) << '\n';
    }
    CHECK(manager.check_access(nexus, CommandClass::Read) ==
          (read_allowed ? Status::Good : Status::ReservationConflict));
    CHECK(manager.check_access(nexus, CommandClass::Write) ==
          (write_allowed ? Status::Good : Status::ReservationConflict));
    CHECK(manager.check_access(nexus, CommandClass::Unmap) ==
          (write_allowed ? Status::Good : Status::ReservationConflict));
    CHECK(manager.check_access(nexus, CommandClass::TestUnitReady) == Status::Good);
    CHECK(manager.check_access(nexus, CommandClass::Inquiry) == Status::Good);
}

PrOutResult register_with_aptpl(PersistentReservations& manager,
                                const ITNexus& nexus, ReservationKey key,
                                bool aptpl) {
    PrOutRequest request;
    request.nexus = nexus;
    request.action = ServiceAction::Register;
    request.reservation_key = 0;
    request.service_action_reservation_key = key;
    request.aptpl = aptpl;
    return manager.process(request);
}

void test_registration_and_generation() {
    PersistentReservations manager;
    CHECK(manager.generation() == 0U);
    CHECK(manager.registration_count() == 0U);

    const PrOutResult first = manager.register_nexus(NEXUS_A, KEY_A);
    CHECK(good(first));
    CHECK(first.generation_incremented);
    CHECK(first.generation == 1U);
    CHECK(manager.generation() == 1U);
    CHECK(manager.registered_key(NEXUS_A) == std::optional<ReservationKey>(KEY_A));

    const PrOutResult same = manager.register_nexus(NEXUS_A, KEY_A, KEY_A);
    CHECK(good(same));
    CHECK(!same.generation_incremented);
    CHECK(manager.generation() == 1U);

    const PrOutResult ignored_zero =
        manager.register_nexus(NEXUS_U, 0U, false, false);
    CHECK(good(ignored_zero));
    CHECK(!manager.is_registered(NEXUS_U));
    CHECK(manager.generation() == 1U);

    const PrOutResult bad_old_key = manager.register_nexus(NEXUS_A, KEY_B, KEY_D);
    CHECK(conflict(bad_old_key));
    CHECK(manager.registered_key(NEXUS_A) == std::optional<ReservationKey>(KEY_A));
    CHECK(manager.generation() == 1U);

    const PrOutResult replaced =
        manager.register_nexus(NEXUS_A, KEY_A, KEY_B);
    CHECK(good(replaced));
    CHECK(replaced.generation_incremented);
    CHECK(manager.registered_key(NEXUS_A) == std::optional<ReservationKey>(KEY_B));
    CHECK(manager.generation() == 2U);

    const PrOutResult ignored_old_key =
        manager.register_nexus(NEXUS_A, KEY_D, KEY_A, true);
    CHECK(good(ignored_old_key));
    CHECK(manager.registered_key(NEXUS_A) == std::optional<ReservationKey>(KEY_A));
    CHECK(manager.generation() == 3U);

    const PrOutResult unregistered =
        manager.unregister_nexus(NEXUS_A, KEY_A);
    CHECK(good(unregistered));
    CHECK(manager.registration_count() == 0U);
    CHECK(manager.generation() == 4U);

    const PrOutResult missing_unregister =
        manager.unregister_nexus(NEXUS_B, 0U);
    CHECK(good(missing_unregister));
    CHECK(manager.generation() == 4U);
}

void test_reserve_release_and_generation() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(manager.register_nexus(NEXUS_B, KEY_B)));
    CHECK(manager.generation() == 2U);

    CHECK(conflict(manager.reserve(NEXUS_U, 0U, ReservationType::WriteExclusive)));
    CHECK(conflict(manager.reserve(NEXUS_A, KEY_B, ReservationType::WriteExclusive)));

    const PrOutResult reserved =
        manager.reserve(NEXUS_A, KEY_A, ReservationType::ExclusiveAccess);
    CHECK(good(reserved));
    CHECK(!reserved.generation_incremented);
    CHECK(manager.generation() == 2U);
    CHECK(manager.reservation_type() == ReservationType::ExclusiveAccess);
    CHECK(manager.reservation().has_value());
    CHECK(manager.reservation()->holder_nexus == std::optional<ITNexus>(NEXUS_A));
    CHECK(manager.reservation()->holder_key == KEY_A);

    const PrOutResult idempotent =
        manager.reserve(NEXUS_A, KEY_A, ReservationType::ExclusiveAccess);
    CHECK(good(idempotent));
    CHECK(manager.generation() == 2U);

    CHECK(conflict(
        manager.reserve(NEXUS_A, KEY_A, ReservationType::WriteExclusive)));
    CHECK(conflict(
        manager.reserve(NEXUS_B, KEY_B, ReservationType::ExclusiveAccess)));

    const PrOutResult other_release = manager.release(NEXUS_B, KEY_B);
    CHECK(good(other_release));
    CHECK(manager.has_reservation());
    CHECK(manager.generation() == 2U);

    CHECK(conflict(manager.release(NEXUS_A, KEY_B)));
    CHECK(conflict(manager.release(NEXUS_U, 0U)));

    const PrOutResult released = manager.release(NEXUS_A, KEY_A);
    CHECK(good(released));
    CHECK(!manager.has_reservation());
    CHECK(manager.generation() == 2U);
    CHECK(good(manager.release(NEXUS_A, KEY_A)));
    CHECK(manager.generation() == 2U);

    CHECK(conflict(
        manager.reserve(NEXUS_U, 0U, ReservationType::WriteExclusive)));
}

struct AccessCase {
    ReservationType type;
    bool registrant_read;
    bool registrant_write;
    bool unregistered_read;
    bool unregistered_write;
};

void test_six_type_access_matrix() {
    const std::vector<AccessCase> cases{
        {ReservationType::WriteExclusive, true, false, true, false},
        {ReservationType::ExclusiveAccess, false, false, false, false},
        {ReservationType::WriteExclusiveRegistrantsOnly, true, true, true, false},
        {ReservationType::ExclusiveAccessRegistrantsOnly, true, true, false, false},
        {ReservationType::WriteExclusiveAllRegistrants, true, true, true, false},
        {ReservationType::ExclusiveAccessAllRegistrants, true, true, false, false},
    };

    for (const AccessCase& current : cases) {
        PersistentReservations manager;
        CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
        CHECK(good(manager.register_nexus(NEXUS_B, KEY_B)));
        CHECK(good(manager.reserve(NEXUS_A, KEY_A, current.type)));

        CHECK(manager.reservation_type() == current.type);
        CHECK(manager.all_registrants() ==
              spc4::is_all_registrants_type(current.type));
        check_data_access(manager, NEXUS_A, true, true);
        check_data_access(manager, NEXUS_B, current.registrant_read,
                          current.registrant_write);
        check_data_access(manager, NEXUS_U, current.unregistered_read,
                          current.unregistered_write);
    }
}

void test_no_reservation_access() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    check_data_access(manager, NEXUS_A, true, true);
    check_data_access(manager, NEXUS_U, true, true);
}

void test_all_registrants_registration_lifecycle() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(manager.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(manager.reserve(NEXUS_A, KEY_A,
                               ReservationType::WriteExclusiveAllRegistrants)));
    CHECK(manager.all_registrants());
    CHECK(!manager.reservation()->holder_nexus.has_value());
    CHECK(manager.generation() == 2U);

    CHECK(good(manager.unregister_nexus(NEXUS_A, KEY_A)));
    CHECK(manager.has_reservation());
    CHECK(manager.all_registrants());
    CHECK(manager.registration_count() == 1U);
    check_data_access(manager, NEXUS_B, true, true);
    CHECK(manager.generation() == 3U);

    const PrOutResult last =
        manager.unregister_nexus(NEXUS_B, KEY_B);
    CHECK(good(last));
    CHECK(!manager.has_reservation());
    CHECK(manager.registration_count() == 0U);
    CHECK(manager.generation() == 4U);
}

void test_release_and_holder_unregistration() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(manager.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(manager.reserve(NEXUS_A, KEY_A,
                               ReservationType::WriteExclusiveRegistrantsOnly)));
    CHECK(manager.generation() == 2U);

    CHECK(good(manager.unregister_nexus(NEXUS_B, KEY_B)));
    CHECK(manager.has_reservation());
    CHECK(manager.reservation()->holder_nexus == std::optional<ITNexus>(NEXUS_A));
    CHECK(manager.generation() == 3U);

    CHECK(good(manager.unregister_nexus(NEXUS_A, KEY_A)));
    CHECK(!manager.has_reservation());
    CHECK(manager.registration_count() == 0U);
    CHECK(manager.generation() == 4U);

    PersistentReservations holder_release;
    CHECK(good(holder_release.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(holder_release.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(holder_release.reserve(
        NEXUS_A, KEY_A, ReservationType::ExclusiveAccessRegistrantsOnly)));
    CHECK(good(holder_release.unregister_nexus(NEXUS_A, KEY_A)));
    CHECK(!holder_release.has_reservation());
    CHECK(holder_release.registration_count() == 1U);
    CHECK(holder_release.next_unit_attention(NEXUS_B) ==
          std::optional<UnitAttention>(UnitAttention::ReservationsReleased));
}

void test_all_registrants_release_by_any_holder() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(manager.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(manager.reserve(
        NEXUS_A, KEY_A, ReservationType::ExclusiveAccessAllRegistrants)));
    CHECK(manager.generation() == 2U);

    CHECK(good(manager.release(NEXUS_B, KEY_B)));
    CHECK(!manager.has_reservation());
    CHECK(manager.registration_count() == 2U);
    CHECK(manager.generation() == 2U);
    CHECK(manager.next_unit_attention(NEXUS_A) ==
          std::optional<UnitAttention>(UnitAttention::ReservationsReleased));
}

void test_preempt_atomic_takeover() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(manager.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(manager.reserve(NEXUS_A, KEY_A, ReservationType::ExclusiveAccess)));
    CHECK(manager.generation() == 2U);

    const PrOutResult preempt = manager.preempt(NEXUS_B, KEY_B, KEY_A);
    CHECK(good(preempt));
    CHECK(preempt.generation_incremented);
    CHECK(preempt.generation == 3U);
    CHECK(!manager.is_registered(NEXUS_A));
    CHECK(manager.is_registered(NEXUS_B));
    CHECK(manager.reservation_type() == ReservationType::ExclusiveAccess);
    CHECK(manager.reservation()->holder_nexus == std::optional<ITNexus>(NEXUS_B));
    CHECK(manager.reservation()->holder_key == KEY_B);
    check_data_access(manager, NEXUS_B, true, true);
    CHECK(manager.check_access(NEXUS_A, CommandClass::Read) ==
          Status::ReservationConflict);
    CHECK(manager.next_unit_attention(NEXUS_A) ==
          std::optional<UnitAttention>(UnitAttention::ReservationsPreempted));

    PersistentReservations retyped;
    CHECK(good(retyped.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(retyped.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(retyped.reserve(NEXUS_A, KEY_A, ReservationType::WriteExclusive)));
    CHECK(good(retyped.preempt(NEXUS_B, KEY_B, KEY_A,
                               ReservationType::ExclusiveAccess)));
    CHECK(retyped.reservation_type() == ReservationType::ExclusiveAccess);
    CHECK(retyped.reservation()->holder_nexus ==
          std::optional<ITNexus>(NEXUS_B));
}

void test_preempt_and_abort() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(manager.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(manager.reserve(NEXUS_A, KEY_A, ReservationType::WriteExclusive)));

    const PrOutResult result =
        manager.preempt_and_abort(NEXUS_B, KEY_B, KEY_A);
    CHECK(good(result));
    CHECK(result.aborted_tasks);
    CHECK(result.generation_incremented);
    CHECK(!manager.is_registered(NEXUS_A));
    CHECK(manager.reservation()->holder_nexus == std::optional<ITNexus>(NEXUS_B));
}

void test_preempt_non_holder_and_failures() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(manager.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(manager.register_nexus(NEXUS_C, KEY_C)));
    CHECK(good(manager.reserve(NEXUS_A, KEY_A, ReservationType::WriteExclusive)));
    CHECK(manager.generation() == 3U);

    const PrOutResult remove_non_holder =
        manager.preempt(NEXUS_B, KEY_B, KEY_C);
    CHECK(good(remove_non_holder));
    CHECK(remove_non_holder.generation == 4U);
    CHECK(!manager.is_registered(NEXUS_C));
    CHECK(manager.reservation()->holder_nexus == std::optional<ITNexus>(NEXUS_A));

    const PrOutResult missing =
        manager.preempt(NEXUS_B, KEY_B, KEY_D);
    CHECK(conflict(missing));
    CHECK(manager.generation() == 4U);

    const PrOutResult unregistered =
        manager.preempt(NEXUS_U, 0U, KEY_A);
    CHECK(conflict(unregistered));
    CHECK(manager.generation() == 4U);

    PersistentReservations non_all;
    CHECK(good(non_all.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(non_all.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(non_all.reserve(NEXUS_A, KEY_A,
                               ReservationType::ExclusiveAccess)));
    const PrOutResult zero_non_all =
        non_all.preempt(NEXUS_B, KEY_B, 0U);
    CHECK(conflict(zero_non_all));
    CHECK(non_all.registration_count() == 2U);
    CHECK(non_all.generation() == 2U);
}

void test_preempt_all_registrants_zero_key() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(manager.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(manager.register_nexus(NEXUS_C, KEY_C)));
    CHECK(good(manager.reserve(
        NEXUS_A, KEY_A, ReservationType::WriteExclusiveAllRegistrants)));
    CHECK(manager.generation() == 3U);

    const PrOutResult preempt =
        manager.preempt(NEXUS_A, KEY_A, 0U);
    CHECK(good(preempt));
    CHECK(preempt.generation_incremented);
    CHECK(preempt.generation == 4U);
    CHECK(manager.registration_count() == 1U);
    CHECK(manager.is_registered(NEXUS_A));
    CHECK(manager.has_reservation());
    CHECK(manager.all_registrants());
    check_data_access(manager, NEXUS_A, true, true);
    CHECK(manager.next_unit_attention(NEXUS_B) ==
          std::optional<UnitAttention>(UnitAttention::ReservationsPreempted));
    CHECK(manager.next_unit_attention(NEXUS_C) ==
          std::optional<UnitAttention>(UnitAttention::ReservationsPreempted));
    CHECK(!manager.has_unit_attention(NEXUS_A));
}

void test_preempt_removes_all_matching_keys() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(manager.register_nexus(NEXUS_B, KEY_C)));
    CHECK(good(manager.register_nexus(NEXUS_C, KEY_C)));
    CHECK(good(manager.reserve(NEXUS_A, KEY_A, ReservationType::WriteExclusive)));
    CHECK(manager.generation() == 3U);

    const PrOutResult result =
        manager.preempt(NEXUS_A, KEY_A, KEY_C);
    CHECK(good(result));
    CHECK(result.generation == 4U);
    CHECK(manager.registration_count() == 1U);
    CHECK(manager.is_registered(NEXUS_A));
    CHECK(manager.reservation()->holder_nexus == std::optional<ITNexus>(NEXUS_A));
    CHECK(manager.next_unit_attention(NEXUS_B) ==
          std::optional<UnitAttention>(UnitAttention::ReservationsPreempted));
    CHECK(manager.next_unit_attention(NEXUS_C) ==
          std::optional<UnitAttention>(UnitAttention::ReservationsPreempted));
}

void test_clear() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(manager.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(manager.register_nexus(NEXUS_C, KEY_C)));
    CHECK(good(manager.reserve(NEXUS_A, KEY_A, ReservationType::ExclusiveAccess)));
    CHECK(manager.generation() == 3U);

    const PrOutResult cleared = manager.clear(NEXUS_C, KEY_C);
    CHECK(good(cleared));
    CHECK(cleared.generation_incremented);
    CHECK(cleared.generation == 4U);
    CHECK(manager.registration_count() == 0U);
    CHECK(!manager.has_reservation());
    CHECK(manager.next_unit_attention(NEXUS_A) ==
          std::optional<UnitAttention>(UnitAttention::ReservationsPreempted));
    CHECK(manager.next_unit_attention(NEXUS_B) ==
          std::optional<UnitAttention>(UnitAttention::ReservationsPreempted));
    CHECK(!manager.has_unit_attention(NEXUS_C));

    PersistentReservations reserved;
    CHECK(good(reserved.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(reserved.reserve(NEXUS_A, KEY_A,
                                ReservationType::WriteExclusive)));
    CHECK(conflict(reserved.clear(NEXUS_U, 0U)));
    CHECK(reserved.has_reservation());
    CHECK(reserved.registration_count() == 1U);

    PersistentReservations empty;
    const PrOutResult empty_clear = empty.clear(NEXUS_U, 0U);
    CHECK(good(empty_clear));
    CHECK(!empty_clear.generation_incremented);
    CHECK(empty.generation() == 0U);
}

void test_report_and_unit_attention_drain() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(good(manager.register_nexus(NEXUS_B, KEY_B)));
    CHECK(good(manager.reserve(
        NEXUS_A, KEY_A, ReservationType::ExclusiveAccessAllRegistrants)));

    const spc4::ReservationReport report = manager.report();
    CHECK(report.generation == 2U);
    CHECK(report.registrations.size() == 2U);
    CHECK(report.reservation.active);
    CHECK(report.reservation.type ==
          ReservationType::ExclusiveAccessAllRegistrants);
    CHECK(report.reservation.all_registrants);

    CHECK(good(manager.unregister_nexus(NEXUS_B, KEY_B)));
    const std::vector<spc4::UnitAttentionEvent> events =
        manager.drain_unit_attentions();
    CHECK(events.empty());
    CHECK(manager.pending_unit_attentions().empty());
}

PrOutResult register_key(PersistentReservations& manager, const ITNexus& nexus,
                         ReservationKey key, bool aptpl) {
    return register_with_aptpl(manager, nexus, key, aptpl);
}

void check_restored_state(const PersistentReservations& manager,
                          std::uint32_t expected_generation,
                          bool expect_all_registrants) {
    CHECK(manager.generation() == expected_generation);
    CHECK(manager.registration_count() == 2U);
    CHECK(manager.registered_key(NEXUS_A) ==
          std::optional<ReservationKey>(KEY_A));
    CHECK(manager.registered_key(NEXUS_B) ==
          std::optional<ReservationKey>(KEY_B));
    CHECK(manager.reservation_type() ==
          (expect_all_registrants
               ? ReservationType::WriteExclusiveAllRegistrants
               : ReservationType::ExclusiveAccessRegistrantsOnly));
    CHECK(manager.all_registrants() == expect_all_registrants);
    if (!expect_all_registrants) {
        CHECK(manager.reservation()->holder_nexus ==
              std::optional<ITNexus>(NEXUS_A));
    }
}

void test_aptpl_power_loss() {
    PersistentReservations non_persistent;
    CHECK(good(register_key(non_persistent, NEXUS_A, KEY_A, false)));
    CHECK(good(register_key(non_persistent, NEXUS_B, KEY_B, false)));
    CHECK(good(non_persistent.reserve(
        NEXUS_A, KEY_A, ReservationType::ExclusiveAccessRegistrantsOnly)));
    const std::string non_persistent_snapshot = non_persistent.snapshot();
    const PersistentReservations rebooted =
        PersistentReservations::from_snapshot(non_persistent_snapshot);
    CHECK(rebooted.registration_count() == 0U);
    CHECK(!rebooted.has_reservation());
    CHECK(rebooted.generation() == 0U);
    CHECK(!rebooted.aptpl());

    PersistentReservations persistent;
    CHECK(good(register_key(persistent, NEXUS_A, KEY_A, true)));
    CHECK(good(register_key(persistent, NEXUS_B, KEY_B, true)));
    CHECK(good(persistent.reserve(
        NEXUS_A, KEY_A, ReservationType::WriteExclusiveAllRegistrants)));
    CHECK(persistent.aptpl());
    const std::uint32_t saved_generation = persistent.generation();
    const std::string snapshot = persistent.snapshot();

    PersistentReservations restored =
        PersistentReservations::from_snapshot(snapshot);
    check_restored_state(restored, saved_generation, true);
    check_data_access(restored, NEXUS_A, true, true);
    check_data_access(restored, NEXUS_B, true, true);
    check_data_access(restored, NEXUS_U, true, false);
    CHECK(restored.aptpl());

    CHECK(good(restored.unregister_nexus(NEXUS_A, KEY_A)));
    CHECK(restored.has_reservation());
    CHECK(good(restored.unregister_nexus(NEXUS_B, KEY_B)));
    CHECK(!restored.has_reservation());
    CHECK(restored.generation() == saved_generation + 2U);

    PersistentReservations holder_snapshot_source;
    CHECK(good(register_key(holder_snapshot_source, NEXUS_A, KEY_A, true)));
    CHECK(good(register_key(holder_snapshot_source, NEXUS_B, KEY_B, true)));
    CHECK(good(holder_snapshot_source.reserve(
        NEXUS_A, KEY_A, ReservationType::ExclusiveAccessRegistrantsOnly)));
    const std::string holder_snapshot = holder_snapshot_source.snapshot();
    PersistentReservations holder_restored;
    CHECK(holder_restored.load_snapshot(holder_snapshot));
    check_restored_state(holder_restored,
                         holder_snapshot_source.generation(), false);
    CHECK(holder_restored.has_unit_attention(NEXUS_B) == false);

    PersistentReservations prior_state;
    CHECK(good(prior_state.register_nexus(NEXUS_C, KEY_C)));
    const std::uint32_t prior_generation = prior_state.generation();
    CHECK(!prior_state.load_snapshot("not a snapshot"));
    CHECK(prior_state.registration_count() == 1U);
    CHECK(prior_state.generation() == prior_generation);

    PersistentReservations power_cycled =
        persistent.power_cycle(snapshot);
    check_restored_state(power_cycled, saved_generation, true);

    persistent.set_aptpl(false);
    const std::string disabled_snapshot = persistent.snapshot();
    const PersistentReservations disabled =
        PersistentReservations::from_snapshot(disabled_snapshot);
    CHECK(disabled.registration_count() == 0U);
    CHECK(!disabled.has_reservation());
    CHECK(disabled.generation() == 0U);

    PersistentReservations last_aptpl_wins;
    CHECK(good(register_key(last_aptpl_wins, NEXUS_A, KEY_A, true)));
    CHECK(good(register_key(last_aptpl_wins, NEXUS_B, KEY_B, false)));
    CHECK(!last_aptpl_wins.aptpl());
    const PersistentReservations last_aptpl_reboot =
        PersistentReservations::from_snapshot(last_aptpl_wins.snapshot());
    CHECK(last_aptpl_reboot.registration_count() == 0U);
    CHECK(last_aptpl_reboot.generation() == 0U);
}

void test_invalid_types_and_snapshot_validation() {
    PersistentReservations manager;
    CHECK(good(manager.register_nexus(NEXUS_A, KEY_A)));
    CHECK(!manager.reserve(NEXUS_A, KEY_A, ReservationType::None).ok());
    CHECK(manager.generation() == 1U);
    CHECK(!manager.has_reservation());

    std::string snapshot = manager.snapshot();
    CHECK(PersistentReservations::try_from_snapshot(snapshot).has_value());
    snapshot.pop_back();
    CHECK(!PersistentReservations::try_from_snapshot(snapshot).has_value());
}

} // namespace

int main() {
    test_registration_and_generation();
    test_reserve_release_and_generation();
    test_six_type_access_matrix();
    test_no_reservation_access();
    test_all_registrants_registration_lifecycle();
    test_release_and_holder_unregistration();
    test_all_registrants_release_by_any_holder();
    test_preempt_atomic_takeover();
    test_preempt_and_abort();
    test_preempt_non_holder_and_failures();
    test_preempt_all_registrants_zero_key();
    test_preempt_removes_all_matching_keys();
    test_clear();
    test_report_and_unit_attention_drain();
    test_aptpl_power_loss();
    test_invalid_types_and_snapshot_validation();

    if (failures != 0) {
        std::cerr << failures << " test checks failed\n";
        return 1;
    }
    std::cout << "all persistent reservation tests passed\n";
    return 0;
}
