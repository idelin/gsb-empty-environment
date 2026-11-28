#include "zns/zns.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using zns::AppendAllocation;
using zns::ErrorCode;
using zns::Lba;
using zns::NamespaceGeometry;
using zns::RecoveryOutcome;
using zns::Status;
using zns::ZoneGeometry;
using zns::ZoneState;
using zns::ZnsNamespace;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        throw std::runtime_error(std::string("check failed at line ") +
                                 std::to_string(line) + ": " + expression);
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void expect_code(const Status& status, ErrorCode expected, int line) {
    if (status.code != expected) {
        throw std::runtime_error(
            std::string("wrong error at line ") + std::to_string(line) +
            ": expected " + zns::to_string(expected) + ", got " +
            zns::to_string(status.code) + " (" + status.message + ")");
    }
}

#define EXPECT_CODE(status, code) expect_code((status), (code), __LINE__)

NamespaceGeometry make_geometry(std::uint32_t mar, std::uint32_t mor,
                                std::uint32_t zasl, std::uint32_t zone_count,
                                std::uint64_t zsze, std::uint64_t zcap) {
    NamespaceGeometry geometry;
    geometry.mar = mar;
    geometry.mor = mor;
    geometry.zasl = zasl;
    geometry.zones.reserve(zone_count);
    for (std::uint32_t index = 0; index < zone_count; ++index) {
        ZoneGeometry zone;
        zone.zslba = static_cast<Lba>(index) * zsze;
        zone.zsze = zsze;
        zone.zcap = zcap;
        geometry.zones.push_back(zone);
    }
    return geometry;
}

void test_capacity_and_alignment() {
    const NamespaceGeometry geometry =
        make_geometry(2U, 2U, 8U, 2U, 16U, 4U);
    ZnsNamespace namespace_instance(geometry);

    EXPECT_CODE(namespace_instance.write(0U, 5U),
                ErrorCode::ZONE_CAPACITY_EXCEEDED);
    auto info = namespace_instance.zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::EMPTY);
    CHECK(info->wp == 0U);
    CHECK(info->remaining_capacity == 4U);
    CHECK(namespace_instance.open_count() == 0U);
    CHECK(namespace_instance.active_count() == 0U);

    EXPECT_CODE(namespace_instance.write(1U, 1U),
                ErrorCode::ZONE_INVALID_WRITE);
    EXPECT_CODE(namespace_instance.write(0U, 4U), ErrorCode::OK);

    info = namespace_instance.zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::FULL);
    CHECK(info->wp == 4U);
    CHECK(!info->wp_available);
    CHECK(namespace_instance.open_count() == 0U);
    CHECK(namespace_instance.active_count() == 0U);
    CHECK(namespace_instance.write(4U, 1U).code ==
          ErrorCode::ZONE_INVALID_WRITE);

    const AppendAllocation oversized =
        namespace_instance.append(16U, 9U);
    CHECK(!oversized);
    EXPECT_CODE(oversized.status, ErrorCode::ZONE_APPEND_LIMIT_EXCEEDED);
    info = namespace_instance.zone_info(16U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::EMPTY);
    CHECK(info->wp == 16U);

    const AppendAllocation over_capacity =
        namespace_instance.append(16U, 5U);
    CHECK(!over_capacity);
    EXPECT_CODE(over_capacity.status, ErrorCode::ZONE_CAPACITY_EXCEEDED);
    info = namespace_instance.zone_info(16U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::EMPTY);
    CHECK(info->wp == 16U);

    const AppendAllocation allocation =
        namespace_instance.append(16U, 4U);
    CHECK(allocation.ok());
    CHECK(allocation.lba == 16U);
    CHECK(allocation.length == 4U);
    info = namespace_instance.zone_info(16U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::FULL);
    CHECK(info->wp == 20U);

    const AppendAllocation full_append =
        namespace_instance.append(16U, 1U);
    CHECK(!full_append);
    CHECK(full_append.status.code == ErrorCode::ZONE_INVALID_WRITE);
    CHECK(namespace_instance.validate_invariants().ok());
}

void test_lru_eviction_and_explicit_protection() {
    const NamespaceGeometry geometry =
        make_geometry(4U, 2U, 4U, 4U, 16U, 16U);
    ZnsNamespace namespace_instance(geometry);

    EXPECT_CODE(namespace_instance.write(0U, 1U), ErrorCode::OK);
    EXPECT_CODE(namespace_instance.write(16U, 1U), ErrorCode::OK);
    EXPECT_CODE(namespace_instance.write(1U, 1U), ErrorCode::OK);
    CHECK(namespace_instance.open_count() == 2U);

    EXPECT_CODE(namespace_instance.open_zone(32U), ErrorCode::OK);
    auto zone0 = namespace_instance.zone_info(0U);
    auto zone1 = namespace_instance.zone_info(16U);
    auto zone2 = namespace_instance.zone_info(32U);
    CHECK(zone0.has_value());
    CHECK(zone1.has_value());
    CHECK(zone2.has_value());
    CHECK(zone0->state == ZoneState::IMPLICITLY_OPEN);
    CHECK(zone1->state == ZoneState::CLOSED);
    CHECK(zone2->state == ZoneState::EXPLICITLY_OPEN);
    CHECK(namespace_instance.open_count() == 2U);

    EXPECT_CODE(namespace_instance.open_zone(48U), ErrorCode::OK);
    zone0 = namespace_instance.zone_info(0U);
    zone1 = namespace_instance.zone_info(16U);
    CHECK(zone0.has_value());
    CHECK(zone1.has_value());
    CHECK(zone0->state == ZoneState::CLOSED);
    CHECK(zone1->state == ZoneState::CLOSED);
    CHECK(namespace_instance.open_count() == 2U);

    EXPECT_CODE(namespace_instance.open_zone(0U),
                ErrorCode::ZONE_TOO_MANY_OPEN);
    zone0 = namespace_instance.zone_info(0U);
    CHECK(zone0.has_value());
    CHECK(zone0->state == ZoneState::CLOSED);

    EXPECT_CODE(namespace_instance.close_zone(32U), ErrorCode::OK);
    CHECK(namespace_instance.open_count() == 1U);
    CHECK(namespace_instance.active_count() == 3U);
    EXPECT_CODE(namespace_instance.open_zone(0U), ErrorCode::OK);
    CHECK(namespace_instance.open_count() == 2U);

    EXPECT_CODE(namespace_instance.open_zone(16U),
                ErrorCode::ZONE_TOO_MANY_OPEN);
    zone1 = namespace_instance.zone_info(16U);
    CHECK(zone1.has_value());
    CHECK(zone1->state == ZoneState::CLOSED);
    CHECK(namespace_instance.validate_invariants().ok());
}

void test_write_and_append_driven_lru() {
    const NamespaceGeometry geometry =
        make_geometry(4U, 2U, 4U, 4U, 16U, 16U);
    ZnsNamespace namespace_instance(geometry);

    EXPECT_CODE(namespace_instance.write(0U, 1U), ErrorCode::OK);
    EXPECT_CODE(namespace_instance.write(16U, 1U), ErrorCode::OK);
    const AppendAllocation second = namespace_instance.append(32U, 2U);
    CHECK(second.ok());
    CHECK(second.lba == 32U);

    auto zone0 = namespace_instance.zone_info(0U);
    auto zone1 = namespace_instance.zone_info(16U);
    auto zone2 = namespace_instance.zone_info(32U);
    CHECK(zone0.has_value());
    CHECK(zone1.has_value());
    CHECK(zone2.has_value());
    CHECK(zone0->state == ZoneState::CLOSED);
    CHECK(zone1->state == ZoneState::IMPLICITLY_OPEN);
    CHECK(zone2->state == ZoneState::IMPLICITLY_OPEN);

    EXPECT_CODE(namespace_instance.write(1U, 1U), ErrorCode::OK);
    zone0 = namespace_instance.zone_info(0U);
    zone1 = namespace_instance.zone_info(16U);
    zone2 = namespace_instance.zone_info(32U);
    CHECK(zone0.has_value());
    CHECK(zone1.has_value());
    CHECK(zone2.has_value());
    CHECK(zone0->state == ZoneState::IMPLICITLY_OPEN);
    CHECK(zone1->state == ZoneState::CLOSED);
    CHECK(zone2->state == ZoneState::IMPLICITLY_OPEN);

    const AppendAllocation fourth = namespace_instance.append(48U, 1U);
    CHECK(fourth.ok());
    CHECK(fourth.lba == 48U);
    zone0 = namespace_instance.zone_info(0U);
    auto zone3 = namespace_instance.zone_info(48U);
    CHECK(zone0.has_value());
    CHECK(zone3.has_value());
    CHECK(zone0->state == ZoneState::IMPLICITLY_OPEN);
    CHECK(zone3->state == ZoneState::IMPLICITLY_OPEN);
    CHECK(namespace_instance.open_count() == 2U);
    CHECK(namespace_instance.active_count() == 4U);
    CHECK(namespace_instance.validate_invariants().ok());
}

void test_mar_and_empty_close() {
    NamespaceGeometry geometry = make_geometry(2U, 2U, 4U, 3U, 16U, 16U);
    ZnsNamespace namespace_instance(geometry);

    EXPECT_CODE(namespace_instance.write(0U, 2U), ErrorCode::OK);
    EXPECT_CODE(namespace_instance.write(16U, 2U), ErrorCode::OK);
    EXPECT_CODE(namespace_instance.write(32U, 1U),
                ErrorCode::ZONE_TOO_MANY_ACTIVE);
    auto info = namespace_instance.zone_info(32U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::EMPTY);
    CHECK(namespace_instance.active_count() == 2U);

    EXPECT_CODE(namespace_instance.finish_zone(0U), ErrorCode::OK);
    CHECK(namespace_instance.active_count() == 1U);
    CHECK(namespace_instance.open_count() == 1U);
    EXPECT_CODE(namespace_instance.write(32U, 1U), ErrorCode::OK);
    CHECK(namespace_instance.active_count() == 2U);
    CHECK(namespace_instance.validate_invariants().ok());

    geometry = make_geometry(1U, 1U, 4U, 2U, 16U, 16U);
    ZnsNamespace empty_close(geometry);
    EXPECT_CODE(empty_close.open_zone(0U), ErrorCode::OK);
    CHECK(empty_close.active_count() == 1U);
    CHECK(empty_close.open_count() == 1U);
    EXPECT_CODE(empty_close.close_zone(0U), ErrorCode::OK);
    CHECK(empty_close.active_count() == 0U);
    CHECK(empty_close.open_count() == 0U);
    info = empty_close.zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::EMPTY);
    CHECK(info->wp == 0U);

    EXPECT_CODE(empty_close.open_zone(16U), ErrorCode::OK);
    EXPECT_CODE(empty_close.open_zone(0U),
                ErrorCode::ZONE_TOO_MANY_ACTIVE);
    EXPECT_CODE(empty_close.close_zone(16U), ErrorCode::OK);
    CHECK(empty_close.active_count() == 0U);
    EXPECT_CODE(empty_close.open_zone(0U), ErrorCode::OK);
    CHECK(empty_close.validate_invariants().ok());
}

void test_state_transitions_and_reset() {
    NamespaceGeometry geometry;
    geometry.mar = 2U;
    geometry.mor = 2U;
    geometry.zasl = 4U;
    geometry.zones.push_back(ZoneGeometry{0U, 16U, 16U, ZoneState::EMPTY});
    geometry.zones.push_back(
        ZoneGeometry{16U, 16U, 16U, ZoneState::READ_ONLY});
    geometry.zones.push_back(
        ZoneGeometry{32U, 16U, 16U, ZoneState::OFFLINE});
    ZnsNamespace namespace_instance(geometry);

    EXPECT_CODE(namespace_instance.write(0U, 4U), ErrorCode::OK);
    EXPECT_CODE(namespace_instance.close_zone(0U), ErrorCode::OK);
    auto info = namespace_instance.zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::CLOSED);
    CHECK(namespace_instance.active_count() == 1U);
    CHECK(namespace_instance.open_count() == 0U);

    EXPECT_CODE(namespace_instance.open_zone(0U), ErrorCode::OK);
    EXPECT_CODE(namespace_instance.finish_zone(0U), ErrorCode::OK);
    info = namespace_instance.zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::FULL);
    CHECK(info->wp == 16U);
    CHECK(!info->wp_available);
    CHECK(namespace_instance.active_count() == 0U);
    CHECK(namespace_instance.open_count() == 0U);
    CHECK(namespace_instance.validate_invariants().ok());

    EXPECT_CODE(namespace_instance.reset_zone(0U), ErrorCode::OK);
    info = namespace_instance.zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::EMPTY);
    CHECK(info->wp == 0U);
    CHECK(info->wp_available);
    CHECK(namespace_instance.active_count() == 0U);

    EXPECT_CODE(namespace_instance.reset_zone(16U), ErrorCode::ZONE_READ_ONLY);
    EXPECT_CODE(namespace_instance.reset_zone(32U), ErrorCode::ZONE_OFFLINE);
    EXPECT_CODE(namespace_instance.finish_zone(16U),
                ErrorCode::ZONE_READ_ONLY);
    EXPECT_CODE(namespace_instance.write(16U, 1U), ErrorCode::ZONE_READ_ONLY);
    EXPECT_CODE(namespace_instance.write(32U, 1U), ErrorCode::ZONE_OFFLINE);

    EXPECT_CODE(namespace_instance.write(0U, 3U), ErrorCode::OK);
    EXPECT_CODE(namespace_instance.finish_zone(0U), ErrorCode::OK);
    info = namespace_instance.zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::FULL);
    CHECK(info->wp == 16U);
    CHECK(namespace_instance.validate_invariants().ok());
}

void test_concurrent_appends() {
    const NamespaceGeometry geometry =
        make_geometry(4U, 4U, 4U, 1U, 256U, 256U);
    ZnsNamespace namespace_instance(geometry);

    constexpr std::uint32_t thread_count = 4U;
    constexpr std::uint32_t appends_per_thread = 64U;
    constexpr std::uint32_t expected_count =
        thread_count * appends_per_thread;

    std::mutex result_mutex;
    std::vector<Lba> allocations;
    allocations.reserve(expected_count);
    std::atomic<bool> failed{false};
    std::vector<std::thread> threads;
    threads.reserve(thread_count);

    for (std::uint32_t thread_index = 0; thread_index < thread_count;
         ++thread_index) {
        threads.emplace_back([&]() {
            for (std::uint32_t index = 0; index < appends_per_thread;
                 ++index) {
                const AppendAllocation allocation =
                    namespace_instance.append(0U, 1U);
                if (!allocation) {
                    failed.store(true);
                    return;
                }
                std::lock_guard<std::mutex> lock(result_mutex);
                allocations.push_back(allocation.lba);
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    CHECK(!failed.load());
    CHECK(allocations.size() == expected_count);
    std::sort(allocations.begin(), allocations.end());
    for (std::uint32_t index = 0; index < expected_count; ++index) {
        CHECK(allocations[static_cast<std::size_t>(index)] ==
              static_cast<Lba>(index));
    }

    auto info = namespace_instance.zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::FULL);
    CHECK(info->wp == 256U);
    CHECK(namespace_instance.open_count() == 0U);
    CHECK(namespace_instance.active_count() == 0U);
    CHECK(namespace_instance.validate_invariants().ok());
}

void test_power_loss_recovery() {
    const NamespaceGeometry geometry =
        make_geometry(4U, 4U, 8U, 1U, 32U, 16U);
    ZnsNamespace namespace_instance(geometry);

    const AppendAllocation first = namespace_instance.append(0U, 4U);
    CHECK(first.ok());
    CHECK(first.lba == 0U);
    const AppendAllocation second = namespace_instance.append(0U, 6U);
    CHECK(second.ok());
    CHECK(second.lba == 4U);
    EXPECT_CODE(namespace_instance.commit(first.lba, first.length),
                ErrorCode::OK);
    const AppendAllocation third = namespace_instance.append(0U, 3U);
    CHECK(third.ok());
    CHECK(third.lba == 10U);

    const zns::NamespaceSnapshot snapshot = namespace_instance.snapshot();
    CHECK(snapshot.zones.size() == 1U);
    CHECK(snapshot.zones[0].wp == 13U);
    CHECK(snapshot.zones[0].durable_wp == 4U);

    RecoveryOutcome recovered = ZnsNamespace::recover(snapshot);
    CHECK(recovered.ok());
    CHECK(recovered.report.persisted_ranges.size() == 1U);
    CHECK(recovered.report.persisted_ranges[0].lba == 0U);
    CHECK(recovered.report.persisted_ranges[0].length == 4U);
    CHECK(recovered.report.discarded_ranges.size() == 1U);
    CHECK(recovered.report.discarded_ranges[0].lba == 4U);
    CHECK(recovered.report.discarded_ranges[0].length == 9U);
    CHECK(recovered.report.unpersisted_append_ranges.size() == 2U);
    CHECK(recovered.report.unpersisted_append_ranges[0].lba == 4U);
    CHECK(recovered.report.unpersisted_append_ranges[0].length == 6U);
    CHECK(recovered.report.unpersisted_append_ranges[1].lba == 10U);
    CHECK(recovered.report.unpersisted_append_ranges[1].length == 3U);

    auto info = recovered.instance->zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::CLOSED);
    CHECK(info->wp == 4U);
    CHECK(info->durable_wp == 4U);
    CHECK(recovered.instance->active_count() == 1U);
    CHECK(recovered.instance->open_count() == 0U);
    CHECK(recovered.instance->validate_invariants().ok());

    const zns::NamespaceSnapshot recovered_snapshot =
        recovered.instance->snapshot();
    CHECK(recovered_snapshot.mappings.size() == 1U);
    CHECK(recovered_snapshot.mappings[0].durable);
    CHECK(recovered_snapshot.mappings[0].length == 4U);

    const AppendAllocation resumed = recovered.instance->append(0U, 2U);
    CHECK(resumed.ok());
    CHECK(resumed.lba == 4U);
    EXPECT_CODE(recovered.instance->commit_zone(0U), ErrorCode::OK);
    const zns::NamespaceSnapshot resumed_snapshot =
        recovered.instance->snapshot();
    RecoveryOutcome resumed_recovery =
        zns::recover_namespace(resumed_snapshot);
    CHECK(resumed_recovery.ok());
    CHECK(resumed_recovery.report.discarded_ranges.empty());
    info = resumed_recovery.instance->zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->wp == 6U);
    CHECK(info->state == ZoneState::CLOSED);
    CHECK(resumed_recovery.instance->validate_invariants().ok());

    ZnsNamespace batched(geometry);
    EXPECT_CODE(batched.write(0U, 2U), ErrorCode::OK);
    EXPECT_CODE(batched.write(2U, 3U), ErrorCode::OK);
    const AppendAllocation batched_append = batched.append(0U, 2U);
    CHECK(batched_append.ok());
    CHECK(batched_append.lba == 5U);
    EXPECT_CODE(batched.commit(0U, 5U), ErrorCode::OK);
    const zns::NamespaceSnapshot partial_snapshot = batched.snapshot();
    CHECK(partial_snapshot.zones[0].durable_wp == 5U);
    EXPECT_CODE(batched.commit(5U, 2U), ErrorCode::OK);
    const zns::NamespaceSnapshot batched_snapshot = batched.snapshot();
    CHECK(batched_snapshot.zones[0].durable_wp == 7U);
    RecoveryOutcome batched_recovery = ZnsNamespace::recover(batched_snapshot);
    CHECK(batched_recovery.ok());
    CHECK(batched_recovery.report.discarded_ranges.empty());
    info = batched_recovery.instance->zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->wp == 7U);
}

void test_recovery_rejects_inconsistent_images() {
    const NamespaceGeometry geometry =
        make_geometry(2U, 2U, 4U, 1U, 16U, 16U);
    ZnsNamespace namespace_instance(geometry);
    EXPECT_CODE(namespace_instance.write(0U, 4U), ErrorCode::OK);
    EXPECT_CODE(namespace_instance.commit_zone(0U), ErrorCode::OK);

    zns::NamespaceSnapshot snapshot = namespace_instance.snapshot();
    snapshot.zones[0].wp = 2U;
    RecoveryOutcome outcome = ZnsNamespace::recover(snapshot);
    CHECK(!outcome);
    EXPECT_CODE(outcome.status, ErrorCode::RECOVERY_INCONSISTENT);

    snapshot = namespace_instance.snapshot();
    CHECK(snapshot.mappings.size() == 1U);
    snapshot.mappings[0].lba = 2U;
    outcome = ZnsNamespace::recover(snapshot);
    CHECK(!outcome);
    EXPECT_CODE(outcome.status, ErrorCode::RECOVERY_INCONSISTENT);
}

void test_finished_zone_recovery_stays_full() {
    const NamespaceGeometry geometry =
        make_geometry(2U, 2U, 4U, 1U, 16U, 16U);
    ZnsNamespace namespace_instance(geometry);
    EXPECT_CODE(namespace_instance.write(0U, 4U), ErrorCode::OK);
    EXPECT_CODE(namespace_instance.commit(0U, 4U), ErrorCode::OK);
    EXPECT_CODE(namespace_instance.finish_zone(0U), ErrorCode::OK);

    const zns::NamespaceSnapshot snapshot = namespace_instance.snapshot();
    RecoveryOutcome outcome = ZnsNamespace::recover(snapshot);
    CHECK(outcome.ok());
    auto info = outcome.instance->zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::FULL);
    CHECK(info->wp == 16U);
    CHECK(!info->wp_available);
    CHECK(outcome.instance->active_count() == 0U);
    CHECK(outcome.report.discarded_ranges.size() == 1U);
    CHECK(outcome.report.discarded_ranges[0].lba == 4U);
    CHECK(outcome.report.discarded_ranges[0].length == 12U);
    CHECK(!outcome.instance->append(0U, 1U));
    EXPECT_CODE(outcome.instance->reset_zone(0U), ErrorCode::OK);
    info = outcome.instance->zone_info(0U);
    CHECK(info.has_value());
    CHECK(info->state == ZoneState::EMPTY);
    CHECK(outcome.instance->validate_invariants().ok());
}

void test_geometry_validation() {
    NamespaceGeometry geometry = make_geometry(1U, 1U, 4U, 1U, 16U, 17U);
    EXPECT_CODE(zns::validate_geometry(geometry),
                ErrorCode::INVALID_GEOMETRY);

    geometry = make_geometry(0U, 0U, 4U, 1U, 16U, 16U);
    EXPECT_CODE(zns::validate_geometry(geometry), ErrorCode::OK);
    ZnsNamespace namespace_instance(geometry);
    EXPECT_CODE(namespace_instance.write(0U, 1U),
                ErrorCode::ZONE_TOO_MANY_ACTIVE);
    CHECK(namespace_instance.validate_invariants().ok());
}

void test_randomized_state_machine() {
    const NamespaceGeometry geometry =
        make_geometry(5U, 3U, 6U, 8U, 64U, 48U);
    ZnsNamespace namespace_instance(geometry);
    std::uint64_t random_state = 0x9e3779b97f4a7c15ULL;
    const auto next_random = [&random_state]() {
        random_state ^= random_state << 13U;
        random_state ^= random_state >> 7U;
        random_state ^= random_state << 17U;
        return random_state;
    };

    for (std::uint32_t step = 0; step < 5000U; ++step) {
        const Lba zone_start = static_cast<Lba>(next_random() % 8U) * 64U;
        auto info = namespace_instance.zone_info(zone_start);
        CHECK(info.has_value());

        switch (next_random() % 7U) {
        case 0U: {
            Lba lba = info->wp;
            const std::uint64_t target = next_random() % 4U;
            if (target == 1U && lba + 1U < info->zslba + info->zsze) {
                ++lba;
            } else if (target == 2U && lba > info->zslba) {
                --lba;
            }
            const std::uint64_t length = 1U + next_random() % 52U;
            static_cast<void>(namespace_instance.write(lba, length));
            break;
        }
        case 1U: {
            const std::uint64_t length = 1U + next_random() % 9U;
            static_cast<void>(
                namespace_instance.append(zone_start, length));
            break;
        }
        case 2U:
            static_cast<void>(namespace_instance.open_zone(zone_start));
            break;
        case 3U:
            static_cast<void>(namespace_instance.close_zone(zone_start));
            break;
        case 4U:
            static_cast<void>(namespace_instance.finish_zone(zone_start));
            break;
        case 5U:
            static_cast<void>(namespace_instance.reset_zone(zone_start));
            break;
        default:
            static_cast<void>(namespace_instance.flush());
            break;
        }

        CHECK(namespace_instance.open_count() <= namespace_instance.mor());
        CHECK(namespace_instance.active_count() <= namespace_instance.mar());
        if ((step % 25U) == 0U) {
            const Status invariant_status =
                namespace_instance.validate_invariants();
            if (!invariant_status) {
                throw std::runtime_error(
                    std::string("randomized invariant failure at step ") +
                    std::to_string(step) + ": " +
                    invariant_status.message);
            }
        }
    }
    CHECK(namespace_instance.validate_invariants().ok());
}

} // namespace

int main() {
    try {
        CHECK(std::string(zns::library_version()) == "1.0.0");
        test_capacity_and_alignment();
        test_lru_eviction_and_explicit_protection();
        test_write_and_append_driven_lru();
        test_mar_and_empty_close();
        test_state_transitions_and_reset();
        test_concurrent_appends();
        test_power_loss_recovery();
        test_recovery_rejects_inconsistent_images();
        test_finished_zone_recovery_stays_full();
        test_geometry_validation();
        test_randomized_state_machine();
    } catch (const std::exception& exception) {
        std::cerr << "test failure: " << exception.what() << '\n';
        return 1;
    }
    std::cout << "all ZNS tests passed\n";
    return 0;
}
