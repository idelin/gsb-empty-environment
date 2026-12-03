// Conformance and precision tests for the fdp_sim library.
// Build with the project's strict warning flags (-Wall -Wextra -Wconversion
// -Werror). Uses only the standard library plus the library under test.

#include "fdp/fdp.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

using namespace fdp;

namespace {

int g_checks = 0;
int g_failures = 0;

void report_failure(const char* file, int line, const std::string& detail) {
    ++g_failures;
    std::printf("  FAIL %s:%d %s\n", file, line, detail.c_str());
}

#define CHECK(cond)                                                                 \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(cond)) {                                                              \
            report_failure(__FILE__, __LINE__, std::string("CHECK failed: ") +     \
                                                 #cond);                            \
        }                                                                           \
    } while (0)

#define CHECK_U64(actual, expected)                                                \
    do {                                                                            \
        const std::uint64_t actual_value =                                         \
            static_cast<std::uint64_t>(actual);                                    \
        const std::uint64_t expected_value =                                       \
            static_cast<std::uint64_t>(expected);                                   \
        ++g_checks;                                                                 \
        if (actual_value != expected_value) {                                      \
            char buffer[160];                                                       \
            std::snprintf(buffer, sizeof(buffer),                                   \
                          "CHECK_U64 failed: %s = %llu, expected %llu", #actual,  \
                          static_cast<unsigned long long>(actual_value),            \
                          static_cast<unsigned long long>(expected_value));          \
            report_failure(__FILE__, __LINE__, buffer);                             \
        }                                                                           \
    } while (0)

#define CHECK_STATUS(result, expected_status)                                       \
    do {                                                                            \
        ++g_checks;                                                                 \
        if ((result).status != (expected_status)) {                                 \
            report_failure(__FILE__, __LINE__,                                      \
                           std::string("status mismatch: ") +                       \
                               status_text((result).status) + " (" #expected_status \
                               ")");                                                \
        }                                                                           \
    } while (0)

FdpConfig base_config() {
    FdpConfig config;
    config.block_size_bytes = 4096U;
    config.ru_capacity_blocks = 4U;
    config.rus_per_group = 6U;
    config.group_count = 1U;
    config.ii_shared_relocation = true;
    return config;
}

bool loc_is(const FdpDevice& device, Lba lba, RgId rg, RuId ru,
            std::uint32_t offset) {
    auto location = device.locate(lba);
    return location.has_value() &&
           *location == PhysicalLocation{rg, ru, offset};
}

void test_config_validation() {
    std::printf("[test] config validation\n");

    CHECK_U64(static_cast<int>(FdpDevice::validate_config(FdpConfig{})),
              static_cast<int>(Status::Ok));

    auto expect_conflict = [](const FdpConfig& config) {
        ++g_checks;
        bool threw = false;
        try {
            FdpDevice device(config);
            (void)device;
        } catch (const FdpConfigError&) {
            threw = true;
        }
        if (!threw) {
            report_failure(__FILE__, __LINE__,
                           "expected FdpConfigError for invalid config");
        }
    };

    FdpConfig bad_block = base_config();
    bad_block.block_size_bytes = 0U;
    expect_conflict(bad_block);

    FdpConfig bad_capacity = base_config();
    bad_capacity.ru_capacity_blocks = 0U;
    expect_conflict(bad_capacity);

    FdpConfig bad_rus = base_config();
    bad_rus.rus_per_group = 1U;
    expect_conflict(bad_rus);

    FdpConfig bad_groups = base_config();
    bad_groups.group_count = 0U;
    expect_conflict(bad_groups);

    FdpConfig duplicate_pid = base_config();
    duplicate_pid.ruhs.push_back({0U, 10U, 0U, Isolation::PersistentlyIsolated, "a"});
    duplicate_pid.ruhs.push_back({1U, 10U, 0U, Isolation::PersistentlyIsolated, "b"});
    expect_conflict(duplicate_pid);

    FdpConfig duplicate_ruh = base_config();
    duplicate_ruh.ruhs.push_back({7U, 10U, 0U, Isolation::PersistentlyIsolated, "a"});
    duplicate_ruh.ruhs.push_back({7U, 11U, 0U, Isolation::PersistentlyIsolated, "b"});
    expect_conflict(duplicate_ruh);

    FdpConfig bad_rg = base_config();
    bad_rg.ruhs.push_back({0U, 10U, 3U, Isolation::PersistentlyIsolated, "a"});
    expect_conflict(bad_rg);

    FdpConfig reserved_pid = base_config();
    reserved_pid.ruhs.push_back(
        {0U, kInvalidId, 0U, Isolation::PersistentlyIsolated, "reserved"});
    expect_conflict(reserved_pid);

    // One Initially Isolated handle with shared relocation needs n+2 RUs.
    FdpConfig ii_headroom = base_config();
    ii_headroom.rus_per_group = 2U;
    ii_headroom.ruhs.push_back(
        {0U, 10U, 0U, Isolation::InitiallyIsolated, "ii"});
    expect_conflict(ii_headroom);

    FdpConfig pi_minimal = base_config();
    pi_minimal.rus_per_group = 2U;
    pi_minimal.ruhs.push_back(
        {0U, 10U, 0U, Isolation::PersistentlyIsolated, "pi"});
    CHECK_U64(static_cast<int>(FdpDevice::validate_config(pi_minimal)),
              static_cast<int>(Status::Ok));

    FdpConfig multi_rg = base_config();
    multi_rg.group_count = 2U;
    multi_rg.rus_per_group = 4U;
    multi_rg.ruhs.push_back(
        {0U, 10U, 0U, Isolation::PersistentlyIsolated, "rg0"});
    multi_rg.ruhs.push_back(
        {1U, 11U, 1U, Isolation::PersistentlyIsolated, "rg1"});
    CHECK_U64(static_cast<int>(FdpDevice::validate_config(multi_rg)),
              static_cast<int>(Status::Ok));
}

void test_basic_mapping_and_dynamic_switch() {
    std::printf("[test] LBA mapping, counts and RU capacity switch\n");
    FdpConfig config = base_config();
    config.ruhs.push_back(
        {0U, 1U, 0U, Isolation::PersistentlyIsolated, "stream"});
    FdpDevice device(config);

    WriteResult fill = device.write_range(0U, 1U, 4U);
    CHECK_STATUS(fill, Status::Ok);
    CHECK_U64(fill.blocks_written, 4U);
    for (std::uint32_t offset = 0; offset < 4U; ++offset) {
        CHECK(loc_is(device, offset, 0U, 0U, offset));
    }

    RuSnapshot ru0 = device.ru_status(0U);
    CHECK(ru0.state == RuState::Active);
    CHECK_U64(ru0.used_blocks, 4U);
    CHECK_U64(ru0.valid_blocks, 4U);
    CHECK_U64(ru0.invalid_blocks, 0U);
    CHECK_U64(device.ruh_status(0U).rotation_count, 0U);

    WriteResult fifth = device.write(4U, 1U);
    CHECK_STATUS(fifth, Status::Ok);
    CHECK(loc_is(device, 4U, 0U, 1U, 0U));
    CHECK(device.ru_status(0U).state == RuState::Closed);
    CHECK_U64(device.ru_status(0U).valid_blocks, 4U);
    CHECK(device.ru_status(1U).state == RuState::Active);
    CHECK_U64(device.ru_status(1U).used_blocks, 1U);
    CHECK_U64(device.ruh_status(0U).rotation_count, 1U);
    const std::vector<RuId> lineage = device.ruh_status(0U).lineage;
    CHECK(lineage.size() == 2U && lineage[0] == 0U && lineage[1] == 1U);

    // Overwrite LBA 0: the old RU0 slot becomes invalid and the new version
    // is appended to the current RU1 cursor.
    WriteResult overwrite = device.write(0U, 1U);
    CHECK_STATUS(overwrite, Status::Ok);
    CHECK(loc_is(device, 0U, 0U, 1U, 1U));
    RuSnapshot old_ru = device.ru_status(0U);
    CHECK_U64(old_ru.valid_blocks, 3U);
    CHECK_U64(old_ru.invalid_blocks, 1U);
    CHECK_U64(old_ru.used_blocks, 4U);
    CHECK_U64(device.ru_status(1U).valid_blocks, 2U);

    CHECK(!device.locate(999U).has_value());
    AuditReport audit = device.audit();
    CHECK(audit.ok);
    for (const std::string& violation : audit.violations) {
        std::printf("    audit: %s\n", violation.c_str());
    }

    WafReport waf = device.waf_report();
    CHECK_U64(waf.host_blocks, 6U);
    CHECK_U64(waf.device_blocks, 6U);
    CHECK_U64(waf.gc_relocated_blocks, 0U);
    CHECK(std::abs(waf.waf - 1.0) < 1e-12);
}

void test_illegal_pid_rejection() {
    std::printf("[test] illegal / unknown PID rejection\n");
    FdpConfig config = base_config();
    config.ruhs.push_back(
        {0U, 10U, 0U, Isolation::PersistentlyIsolated, "legal"});
    FdpDevice device(config);

    WriteResult bad = device.write(7U, 999U);
    CHECK_STATUS(bad, Status::InvalidPlacementId);
    CHECK_U64(bad.blocks_written, 0U);
    CHECK_U64(device.host_blocks_written(), 0U);
    CHECK_U64(device.rejected_writes(), 1U);
    CHECK(!device.locate(7U).has_value());

    WriteResult bad_range = device.write_range(100U, 777U, 3U);
    CHECK_STATUS(bad_range, Status::InvalidPlacementId);
    CHECK_U64(bad_range.blocks_written, 0U);
    CHECK_U64(device.rejected_writes(), 4U);
    CHECK_U64(device.host_blocks_written(), 0U);

    WriteResult reserved = device.write(1U, kInvalidId);
    CHECK_STATUS(reserved, Status::InvalidPlacementId);
    CHECK_U64(device.rejected_writes(), 5U);

    // The legal PID still routes normally after rejections.
    WriteResult legal = device.write(2U, 10U);
    CHECK_STATUS(legal, Status::Ok);
    CHECK(loc_is(device, 2U, 0U, 0U, 0U));
    CHECK_U64(device.host_blocks_written(), 1U);
    CHECK(device.audit().ok);

    bool saw_reject_event = false;
    for (const EventRecord& event : device.events()) {
        if (event.kind == EventKind::PlacementRejected) {
            saw_reject_event = true;
        }
    }
    CHECK(saw_reject_event);
}

void test_gc_worst_victim_pi_writeback() {
    std::printf("[test] worst-invalid victim GC and PI write-back\n");
    FdpConfig config = base_config();  // C=4, R=6
    config.ruhs.push_back(
        {0U, 1U, 0U, Isolation::PersistentlyIsolated, "cold"});
    config.ruhs.push_back(
        {1U, 2U, 0U, Isolation::PersistentlyIsolated, "hot"});
    FdpDevice device(config);

    CHECK_STATUS(device.write_range(100U, 1U, 4U), Status::Ok);
    CHECK_STATUS(device.write_range(200U, 2U, 4U), Status::Ok);
    // Overwrite two of the four hot blocks in the full RU1; this leaves RU1
    // with two invalid and two valid blocks and rotates the hot RUH to RU2.
    CHECK_STATUS(device.write(200U, 2U), Status::Ok);
    CHECK_STATUS(device.write(201U, 2U), Status::Ok);

    GcResult gc1 = device.gc_once(0U);
    CHECK_STATUS(gc1, Status::Ok);
    CHECK_U64(gc1.victim_ru, 1U);  // RU1 invalid=2 beats cold RU0 invalid=0.
    CHECK_U64(gc1.relocated_blocks, 2U);
    CHECK_U64(gc1.erase_count, 1U);
    CHECK(loc_is(device, 202U, 0U, 2U, 2U));
    CHECK(loc_is(device, 203U, 0U, 2U, 3U));
    RuSnapshot reclaimed = device.ru_status(1U);
    CHECK(reclaimed.state == RuState::Free);
    CHECK_U64(reclaimed.erase_count, 1U);
    CHECK_U64(reclaimed.relocated_blocks, 2U);

    // Explicit I/O Management Send RUHU remaps the cold RUH onto the free RU1.
    IoManagementSendResult remap = device.ruh_update({0U});
    CHECK_STATUS(remap, Status::Ok);
    CHECK(remap.handles.size() == 1U);
    CHECK_U64(remap.handles[0].old_ru, 0U);
    CHECK_U64(remap.handles[0].new_ru, 1U);
    CHECK_U64(device.ruh_status(0U).active_ru, 1U);

    // Two more hot overwrites create RU2 as the worst victim (invalid=2 vs
    // cold RU0 invalid=0); its valid blocks must return to the hot RUH target.
    CHECK_STATUS(device.write(202U, 2U), Status::Ok);
    CHECK_STATUS(device.write(203U, 2U), Status::Ok);
    GcResult gc2 = device.gc_once(0U);
    CHECK_STATUS(gc2, Status::Ok);
    CHECK_U64(gc2.victim_ru, 2U);
    CHECK_U64(gc2.relocated_blocks, 2U);

    CHECK(loc_is(device, 200U, 0U, 3U, 2U));
    CHECK(loc_is(device, 201U, 0U, 3U, 3U));
    CHECK(loc_is(device, 202U, 0U, 3U, 0U));
    CHECK(loc_is(device, 203U, 0U, 3U, 1U));
    // Cold data stayed in its original isolated RU0 and was never relocated.
    for (std::uint32_t offset = 0; offset < 4U; ++offset) {
        CHECK(loc_is(device, 100U + offset, 0U, 0U, offset));
    }

    WafReport waf = device.waf_report();
    CHECK_U64(waf.host_blocks, 12U);
    CHECK_U64(waf.device_blocks, 16U);
    CHECK_U64(waf.gc_relocated_blocks, 4U);
    CHECK_U64(waf.gc_cycles, 2U);
    CHECK_U64(waf.waf_numerator, 16U);
    CHECK_U64(waf.waf_denominator, 12U);
    CHECK(std::abs(waf.waf - (16.0 / 12.0)) < 1e-12);

    AuditReport audit = device.audit();
    CHECK(audit.ok);
    for (const std::string& violation : audit.violations) {
        std::printf("    audit: %s\n", violation.c_str());
    }

    // Every slot in the hot RUH's RU3 carries hot-RUH provenance only; the
    // cold RUH's RU0/RU1 never share a physical RU with the hot stream.
    RuSnapshot hot_ru = device.ru_status(3U);
    CHECK(hot_ru.owner_ruh == 1U);
    CHECK_U64(hot_ru.valid_blocks, 4U);
    RuSnapshot cold_ru0 = device.ru_status(0U);
    CHECK(cold_ru0.owner_ruh == 0U);
    CHECK_U64(cold_ru0.valid_blocks, 4U);
}

void test_io_management_send() {
    std::printf("[test] I/O Management Send RUH update and error handling\n");
    FdpConfig config = base_config();
    config.rus_per_group = 4U;
    config.ruhs.push_back(
        {0U, 1U, 0U, Isolation::PersistentlyIsolated, "a"});
    config.ruhs.push_back(
        {1U, 2U, 0U, Isolation::PersistentlyIsolated, "b"});
    FdpDevice device(config);

    CHECK_STATUS(device.write_range(0U, 1U, 2U), Status::Ok);
    IoManagementSendResult result =
        device.io_management_send(IoMgmtAction::ReclaimUnitHandleUpdate, {0U});
    CHECK_STATUS(result, Status::Ok);
    CHECK(result.action == IoMgmtAction::ReclaimUnitHandleUpdate);
    CHECK(result.handles.size() == 1U);
    CHECK_STATUS(result.handles[0], Status::Ok);
    CHECK_U64(result.handles[0].old_ru, 0U);
    CHECK_U64(result.handles[0].new_ru, 2U);
    CHECK_U64(device.ruh_status(0U).active_ru, 2U);
    CHECK(device.ru_status(0U).state == RuState::Closed);
    CHECK(device.ru_status(2U).state == RuState::Active);

    CHECK_STATUS(device.write(5U, 1U), Status::Ok);
    CHECK(loc_is(device, 5U, 0U, 2U, 0U));

    IoManagementSendResult unknown = device.ruh_update({99U});
    CHECK_STATUS(unknown, Status::InvalidRuh);
    CHECK(unknown.handles.size() == 1U);
    CHECK_STATUS(unknown.handles[0], Status::InvalidRuh);

    IoManagementSendResult all = device.ruh_update({});
    CHECK_STATUS(all, Status::Ok);
    CHECK(all.handles.size() == 2U);

    IoManagementSendResult bad_action =
        device.io_management_send(static_cast<IoMgmtAction>(9U), {});
    CHECK_STATUS(bad_action, Status::NotSupported);
    CHECK(device.audit().ok);
}

void test_initially_vs_persistently_isolated() {
    std::printf("[test] II GC merge vs PI write-back semantics\n");

    auto run_semantics = [](Isolation kind, bool shared_relocation) {
        FdpConfig config = base_config();  // C=4, R=6
        config.ii_shared_relocation = shared_relocation;
        config.ruhs.push_back({0U, 10U, 0U, kind, "stream-a"});
        config.ruhs.push_back({1U, 11U, 0U, kind, "stream-b"});
        FdpDevice device(config);
        CHECK_STATUS(device.write_range(0U, 10U, 3U), Status::Ok);
        CHECK_STATUS(device.write_range(100U, 11U, 3U), Status::Ok);
        CHECK_STATUS(device.ruh_update({0U}), Status::Ok);
        CHECK_STATUS(device.ruh_update({1U}), Status::Ok);
        GcResult gc1 = device.gc_once(0U);
        GcResult gc2 = device.gc_once(0U);
        CHECK_STATUS(gc1, Status::Ok);
        CHECK_STATUS(gc2, Status::Ok);
        CHECK(device.audit().ok);
        return device;
    };

    // Initially Isolated with NVMe-faithful shared relocation: the two
    // streams' relocated blocks merge into one per-RG shared target RU.
    FdpDevice ii = run_semantics(Isolation::InitiallyIsolated, true);
    CHECK_U64(ii.rg_status(0U).shared_ii_target, 1U);
    CHECK(loc_is(ii, 0U, 0U, 0U, 0U));
    CHECK(loc_is(ii, 1U, 0U, 0U, 1U));
    CHECK(loc_is(ii, 2U, 0U, 0U, 2U));
    CHECK(loc_is(ii, 100U, 0U, 0U, 3U));  // First B block shares RU0 with A.
    CHECK(loc_is(ii, 101U, 0U, 1U, 0U));
    CHECK(loc_is(ii, 102U, 0U, 1U, 1U));
    RuSnapshot shared_ru0 = ii.ru_status(0U);
    CHECK(shared_ru0.state == RuState::Closed);
    CHECK(shared_ru0.owner_ruh == kSharedGcOwner);
    CHECK_U64(shared_ru0.valid_blocks, 4U);

    // Persistently Isolated: each stream's copies return to its own RUH
    // target lineage; no shared relocation RU is ever created.
    FdpDevice pi = run_semantics(Isolation::PersistentlyIsolated, true);
    CHECK_U64(pi.rg_status(0U).shared_ii_target, kInvalidId);
    CHECK(loc_is(pi, 0U, 0U, 2U, 0U));
    CHECK(loc_is(pi, 1U, 0U, 2U, 1U));
    CHECK(loc_is(pi, 2U, 0U, 2U, 2U));
    CHECK(loc_is(pi, 100U, 0U, 3U, 0U));
    CHECK(loc_is(pi, 101U, 0U, 3U, 1U));
    CHECK(loc_is(pi, 102U, 0U, 3U, 2U));
    CHECK(pi.ru_status(2U).owner_ruh == 0U);
    CHECK(pi.ru_status(3U).owner_ruh == 1U);

    // Strict policy flag forces per-RUH write-back even for II handles.
    FdpDevice strict = run_semantics(Isolation::InitiallyIsolated, false);
    CHECK_U64(strict.rg_status(0U).shared_ii_target, kInvalidId);
    CHECK(loc_is(strict, 0U, 0U, 2U, 0U));
    CHECK(loc_is(strict, 100U, 0U, 3U, 0U));
}

void test_multiple_reclaim_groups() {
    std::printf("[test] multiple Reclaim Groups stay isolated\n");
    FdpConfig config = base_config();
    config.group_count = 2U;
    config.rus_per_group = 4U;
    config.ruhs.push_back(
        {0U, 1U, 0U, Isolation::PersistentlyIsolated, "rg0"});
    config.ruhs.push_back(
        {1U, 2U, 1U, Isolation::PersistentlyIsolated, "rg1"});
    FdpDevice device(config);

    CHECK_STATUS(device.write_range(0U, 1U, 4U), Status::Ok);    // RG0 RU0
    CHECK_STATUS(device.write_range(100U, 2U, 4U), Status::Ok);  // RG1 RU4
    CHECK_STATUS(device.ruh_update({0U}), Status::Ok);          // RG0 -> RU1

    GcResult gc0 = device.gc_once(0U);
    CHECK_STATUS(gc0, Status::Ok);
    CHECK_U64(gc0.victim_ru, 0U);
    CHECK_U64(gc0.relocated_blocks, 4U);
    for (std::uint32_t offset = 0; offset < 4U; ++offset) {
        CHECK(loc_is(device, offset, 0U, 1U, offset));
    }
    CHECK_U64(device.rg_status(0U).gc_cycles, 1U);
    CHECK_U64(device.rg_status(1U).gc_cycles, 0U);
    CHECK(device.ru_status(4U).state == RuState::Active);
    CHECK_U64(device.ru_status(4U).valid_blocks, 4U);

    CHECK_STATUS(device.ruh_update({1U}), Status::Ok);  // RG1 -> RU5
    GcResult gc1 = device.gc_once(1U);
    CHECK_STATUS(gc1, Status::Ok);
    CHECK_U64(gc1.victim_ru, 4U);
    CHECK_U64(gc1.relocated_blocks, 4U);
    for (std::uint32_t offset = 0; offset < 4U; ++offset) {
        CHECK(loc_is(device, 100U + offset, 1U, 5U, offset));
    }
    CHECK(device.audit().ok);
}

// Canonical hot/cold mixed vs FDP-isolated workload. The exact sequence and
// expected counters are independently cross-checked against a Python reference
// model (byte-identical snapshots under differential fuzzing).
void run_canonical_sequence(FdpDevice& device, PlacementId cold_pid,
                           PlacementId hot_pid) {
    // Two cold blocks first (LBAs 0..1) and the initial hot versions (8..9).
    CHECK_STATUS(device.write(0U, cold_pid), Status::Ok);
    CHECK_STATUS(device.write(1U, cold_pid), Status::Ok);
    CHECK_STATUS(device.write(8U, hot_pid), Status::Ok);
    CHECK_STATUS(device.write(9U, hot_pid), Status::Ok);

    std::uint32_t cold_index = 2U;
    for (std::uint32_t round = 0; round < 24U; ++round) {
        // Sprinkle two new cold blocks per round until the K=8 cold set is
        // placed (rounds 0..2), interleaved with hot churn.
        for (std::uint32_t batch = 0; batch < 2U; ++batch) {
            if (cold_index < 8U) {
                CHECK_STATUS(device.write(static_cast<Lba>(cold_index),
                                          cold_pid),
                             Status::Ok);
                ++cold_index;
            }
        }
        // One churn round over the two hot LBAs.
        CHECK_STATUS(device.write(8U, hot_pid), Status::Ok);
        CHECK_STATUS(device.write(9U, hot_pid), Status::Ok);
    }
    CHECK_U64(cold_index, 8U);
}

void test_waf_comparison_exact() {
    std::printf("[test] exact hot/cold mixed vs FDP isolated WAF comparison\n");

    FdpConfig mixed_config;
    mixed_config.ru_capacity_blocks = 4U;
    mixed_config.rus_per_group = 4U;
    mixed_config.group_count = 1U;
    mixed_config.ruhs.push_back(
        {0U, 1U, 0U, Isolation::PersistentlyIsolated, "legacy-mixed"});
    FdpDevice mixed(mixed_config);
    run_canonical_sequence(mixed, 1U, 1U);
    AuditReport mixed_audit = mixed.audit();
    CHECK(mixed_audit.ok);
    for (const std::string& violation : mixed_audit.violations) {
        std::printf("    mixed audit: %s\n", violation.c_str());
    }
    WafReport mixed_waf = mixed.waf_report();
    // Exact verified accounting: 58 host blocks, 42 GC relocations,
    // 21 GC cycles -> device writes 100, WAF = 100/58 = 50/29.
    CHECK_U64(mixed_waf.host_blocks, 58U);
    CHECK_U64(mixed_waf.device_blocks, 100U);
    CHECK_U64(mixed_waf.gc_relocated_blocks, 42U);
    CHECK_U64(mixed_waf.gc_cycles, 21U);
    CHECK_U64(mixed_waf.waf_numerator, 100U);
    CHECK_U64(mixed_waf.waf_denominator, 58U);
    CHECK(std::abs(mixed_waf.waf - (100.0 / 58.0)) < 1e-12);
    // Mixed placement co-locates a cold LBA (0) with a hot LBA (8) in RU0.
    CHECK(loc_is(mixed, 0U, 0U, 0U, 1U));
    CHECK(loc_is(mixed, 8U, 0U, 0U, 0U));
    CHECK(mixed.locate(0U)->ru_id == mixed.locate(8U)->ru_id);

    FdpConfig fdp_config;
    fdp_config.ru_capacity_blocks = 4U;
    fdp_config.rus_per_group = 4U;
    fdp_config.group_count = 1U;
    fdp_config.ruhs.push_back(
        {0U, 20U, 0U, Isolation::PersistentlyIsolated, "cold"});
    fdp_config.ruhs.push_back(
        {1U, 10U, 0U, Isolation::PersistentlyIsolated, "hot"});
    FdpDevice fdp(fdp_config);
    run_canonical_sequence(fdp, 20U, 10U);
    AuditReport fdp_audit = fdp.audit();
    CHECK(fdp_audit.ok);
    for (const std::string& violation : fdp_audit.violations) {
        std::printf("    fdp audit: %s\n", violation.c_str());
    }
    WafReport fdp_waf = fdp.waf_report();
    // FDP isolation: every GC cycle reclaims fully-dead hot RUs with zero
    // valid relocation; cold RUs are never victims. WAF is exactly 1.0.
    CHECK_U64(fdp_waf.host_blocks, 58U);
    CHECK_U64(fdp_waf.device_blocks, 58U);
    CHECK_U64(fdp_waf.gc_relocated_blocks, 0U);
    CHECK_U64(fdp_waf.gc_cycles, 11U);
    CHECK(std::abs(fdp_waf.waf - 1.0) < 1e-12);

    // Every cold LBA lives in a RUH0-owned RU and every hot LBA in a
    // RUH1-owned RU: the physical isolation invariant holds end to end.
    for (Lba cold_lba = 0U; cold_lba < 8U; ++cold_lba) {
        auto location = fdp.locate(cold_lba);
        CHECK(location.has_value());
        if (location) {
            CHECK(fdp.ru_status(location->ru_id).owner_ruh == 0U);
        }
    }
    for (Lba hot_lba = 8U; hot_lba <= 9U; ++hot_lba) {
        auto location = fdp.locate(hot_lba);
        CHECK(location.has_value());
        if (location) {
            CHECK(fdp.ru_status(location->ru_id).owner_ruh == 1U);
        }
    }

    CHECK(mixed_waf.waf > fdp_waf.waf + 0.5);
    std::printf("    WAF mixed=%.6f (%llu/%llu)  FDP=%.6f (%llu/%llu)\n",
                mixed_waf.waf,
                static_cast<unsigned long long>(mixed_waf.device_blocks),
                static_cast<unsigned long long>(mixed_waf.host_blocks),
                fdp_waf.waf,
                static_cast<unsigned long long>(fdp_waf.device_blocks),
                static_cast<unsigned long long>(fdp_waf.host_blocks));
}

void test_randomized_stress() {
    std::printf("[test] randomized stress with audit invariants\n");
    std::mt19937_64 rng(20261204ULL);
    for (int seed = 0; seed < 80; ++seed) {
        FdpConfig config;
        config.block_size_bytes = 4096U;
        config.ru_capacity_blocks = static_cast<std::uint32_t>(8U + rng() % 9U);
        config.group_count = (rng() & 1U) ? 2U : 1U;
        config.rus_per_group = static_cast<std::uint16_t>(8U + rng() % 7U);
        config.ii_shared_relocation = (rng() & 1U) != 0U;

        std::vector<PlacementId> pids;
        std::vector<RuhId> ruh_ids;
        const std::uint16_t groups = config.group_count;
        for (RgId group = 0; group < groups; ++group) {
            const int handles = 1 + static_cast<int>(rng() % 2U);
            for (int handle = 0; handle < handles; ++handle) {
                const RuhId ruh_id = static_cast<RuhId>(ruh_ids.size());
                const PlacementId pid = static_cast<PlacementId>(100U + pids.size());
                const Isolation isolation =
                    (rng() & 1U) ? Isolation::InitiallyIsolated
                                 : Isolation::PersistentlyIsolated;
                config.ruhs.push_back(
                    {ruh_id, pid, group, isolation, "stress"});
                pids.push_back(pid);
                ruh_ids.push_back(ruh_id);
            }
        }

        FdpDevice device(config);
        const std::uint64_t lba_span =
            static_cast<std::uint64_t>(config.ru_capacity_blocks) *
            config.rus_per_group / 4U + 8U;

        for (int op = 0; op < 150; ++op) {
            const int choice = static_cast<int>(rng() % 100U);
            if (choice < 78) {
                const Lba lba = static_cast<Lba>(rng() % lba_span);
                const bool illegal = (rng() % 10U == 0U);
                const PlacementId pid =
                    illegal ? static_cast<PlacementId>(9999U)
                            : pids[rng() % pids.size()];
                const BlockCount count = (rng() % 5U == 0U) ? 2U : 1U;
                WriteResult result = device.write_range(lba, pid, count);
                if (illegal) {
                    CHECK_STATUS(result, Status::InvalidPlacementId);
                } else {
                    CHECK_STATUS(result, Status::Ok);
                    if (result.status != Status::Ok) {
                        return;
                    }
                }
            } else if (choice < 92) {
                GcResult gc = device.gc_once(
                    static_cast<RgId>(rng() % groups));
                if (gc.status != Status::Ok &&
                    gc.status != Status::NoReclaimableRu) {
                    ++g_failures;
                    std::printf("  stress gc unexpected status seed=%d op=%d: %s\n",
                                seed, op, status_text(gc.status));
                    return;
                }
            } else {
                IoManagementSendResult remap = device.ruh_update(
                    {ruh_ids[rng() % ruh_ids.size()]});
                if (remap.status != Status::Ok) {
                    ++g_failures;
                    std::printf("  stress ruh_update failure seed=%d op=%d: %s\n",
                                seed, op, status_text(remap.status));
                    return;
                }
            }
            AuditReport audit = device.audit();
            if (!audit.ok) {
                ++g_failures;
                std::printf("  stress audit failure seed=%d op=%d\n", seed, op);
                for (const std::string& violation : audit.violations) {
                    std::printf("    %s\n", violation.c_str());
                }
                return;
            }
            ++g_checks;
        }
    }
}

}  // namespace

int main() {
    std::printf("fdp_sim test suite (C++17, strict warnings)\n");
    test_config_validation();
    test_basic_mapping_and_dynamic_switch();
    test_illegal_pid_rejection();
    test_gc_worst_victim_pi_writeback();
    test_io_management_send();
    test_initially_vs_persistently_isolated();
    test_multiple_reclaim_groups();
    test_waf_comparison_exact();
    test_randomized_stress();
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
