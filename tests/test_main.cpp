#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "tzc400/tzc400.hpp"

using namespace tzc400;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                      \
    do {                                                                      \
        ++g_checks;                                                           \
        if (!(condition)) {                                                   \
            ++g_failures;                                                     \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << " "        \
                      << #condition << '\n';                                  \
        }                                                                     \
    } while (0)

uint32_t make_build_config(uint32_t address_width, uint32_t filter_count,
                           bool gate_keeper = true,
                           bool speculation = false) {
    return ((address_width - 1u) & kBuildConfigAddressWidthMask)
               << kBuildConfigAddressWidthShift |
           ((filter_count - 1u) & kBuildConfigFilterMask)
               << kBuildConfigFilterShift |
           (gate_keeper ? kBuildConfigGateKeeperPresentBit : 0u) |
           (speculation ? kBuildConfigSpeculationPresentBit : 0u);
}

uint32_t make_gate_keeper(uint32_t filter_count) {
    const uint32_t mask = (uint32_t{1u} << filter_count) - 1u;
    return mask | (mask << kGateOpenWriteShift);
}

uint32_t make_attributes(uint32_t filter_mask, uint8_t subregion_disable,
                         bool secure_read, bool secure_write) {
    return (filter_mask & kAttrFilterEnableMask) << kAttrFilterEnableShift |
           (static_cast<uint32_t>(subregion_disable) &
            kAttrSubregionDisableMask)
               << kAttrSubregionDisableShift |
           (secure_read ? kAttrSecureReadEnableBit : 0u) |
           (secure_write ? kAttrSecureWriteEnableBit : 0u);
}

uint32_t make_id_access(uint16_t nsaid_read, uint16_t nsaid_write) {
    return (static_cast<uint32_t>(nsaid_read) & kIdAccessNsaidMask)
               << kIdAccessNsaidReadShift |
           (static_cast<uint32_t>(nsaid_write) & kIdAccessNsaidMask)
               << kIdAccessNsaidWriteShift;
}

void set_region(RegisterSnapshot &snapshot, uint32_t index, uint64_t base,
                uint64_t top, uint32_t attributes, uint32_t id_access) {
    RawRegionRegisters &raw = snapshot.regions[index];
    raw.base_low = static_cast<uint32_t>(base & 0xFFFFFFFFu);
    raw.base_high = static_cast<uint32_t>(base >> 32);
    raw.top_low = static_cast<uint32_t>(top & 0xFFFFFFFFu);
    raw.top_high = static_cast<uint32_t>(top >> 32);
    raw.attributes = attributes;
    raw.id_access = id_access;
}

// Baseline 32-bit, two-filter TZC-400:
//   region 1 : 0x80000000..0x80007FFF 32 KiB secure TEE/BL31 private
//   region 2 : 0x81000000..0x8100FFFF 64 KiB shared NS memory
//   region 3 : 0x82000000..0x8200FFFF 64 KiB read-only firmware
RegisterSnapshot make_baseline_snapshot() {
    RegisterSnapshot snapshot;
    snapshot.build_config = make_build_config(32u, 2u);
    snapshot.gate_keeper = make_gate_keeper(2u);

    const uint32_t both_filters = 0x3u;
    set_region(snapshot, 0u, 0u, UINT64_C(0xFFFFFFFF),
               make_attributes(both_filters, 0u, true, true),
               make_id_access(0u, 0u)); // default: NS denied
    set_region(snapshot, 1u, UINT64_C(0x80000000),
               UINT64_C(0x80007FFF),
               make_attributes(both_filters, 0u, true, true),
               make_id_access(0u, 0u)); // secure only
    set_region(snapshot, 2u, UINT64_C(0x81000000),
               UINT64_C(0x8100FFFF),
               make_attributes(both_filters, 0u, true, true),
               make_id_access(0xFFFFu, 0xFFFFu)); // shared with all NSAIDs
    set_region(snapshot, 3u, UINT64_C(0x82000000),
               UINT64_C(0x8200FFFF),
               make_attributes(both_filters, 0u, true, true),
               make_id_access(0xFFFFu, 0u)); // firmware: read only for NS
    return snapshot;
}

AuditPolicy make_baseline_policy() {
    AuditPolicy policy;
    policy.secure_private_ranges.push_back(
        AddressRange{UINT64_C(0x80000000), UINT64_C(0x80008000)});
    policy.shared_ranges.push_back(
        AddressRange{UINT64_C(0x81000000), UINT64_C(0x81010000)});

    NsaidPolicy dma1;
    dma1.nsaid = 1u;
    dma1.whitelist.push_back(
        AddressRange{UINT64_C(0x81000000), UINT64_C(0x81010000)});
    dma1.read_only_ranges.push_back(
        AddressRange{UINT64_C(0x82000000), UINT64_C(0x82010000)});

    NsaidPolicy dma2;
    dma2.nsaid = 2u;
    dma2.exclusive_buffers.push_back(
        AddressRange{UINT64_C(0x83000000), UINT64_C(0x83001000)});
    policy.nsaid_policies.push_back(dma1);
    policy.nsaid_policies.push_back(dma2);
    return policy;
}

struct Parsed {
    TzcModel model;
    Report report;
    PermissionTable table;

    static Parsed build(const RegisterSnapshot &snapshot) {
        Report report;
        TzcModel model = parse_snapshot(snapshot, report);
        PermissionTable table = PermissionTable::build(model, report);
        return Parsed{std::move(model), std::move(report), std::move(table)};
    }
};

using TestFn = std::function<void()>;
std::vector<std::pair<std::string, TestFn>> g_tests;

} // namespace

static void test_legal_full_division() {
    Parsed parsed = Parsed::build(make_baseline_snapshot());
    CHECK(!parsed.report.has_error());

    const TzcModel &model = parsed.model;
    CHECK(model.address_width == 32u);
    CHECK(model.filter_count == 2u);
    CHECK(model.regions[0].top == UINT64_C(0xFFFFFFFF));
    CHECK(model.regions[1].enabled);
    CHECK(!model.regions[4].enabled);

    // Secure private region: secure access allowed, every NSAID blocked.
    CHECK(parsed.table.decide(UINT64_C(0x80000100), 0u,
                              SecurityState::Secure, AccessKind::Read, 0u) ==
          Decision::Allow);
    CHECK(parsed.table.decide(UINT64_C(0x80007FFF), 1u,
                              SecurityState::NonSecure, AccessKind::Write,
                              7u) == Decision::Deny);

    // Shared region: NSAID read/write allowed on both filters.
    CHECK(parsed.table.decide(UINT64_C(0x81000000), 0u,
                              SecurityState::NonSecure, AccessKind::Read,
                              1u) == Decision::Allow);
    CHECK(parsed.table.decide(UINT64_C(0x8100FFFF), 1u,
                              SecurityState::NonSecure, AccessKind::Write,
                              15u) == Decision::Allow);

    // Firmware region: NSAID read allowed, write denied.
    CHECK(parsed.table.decide(UINT64_C(0x82000000), 0u,
                              SecurityState::NonSecure, AccessKind::Read,
                              1u) == Decision::Allow);
    CHECK(parsed.table.decide(UINT64_C(0x8200FFFF), 0u,
                              SecurityState::NonSecure, AccessKind::Write,
                              1u) == Decision::Deny);

    // Unconfigured memory falls back to region 0, which denies NS access.
    CHECK(parsed.table.decide(0u, 0u, SecurityState::NonSecure,
                              AccessKind::Read, 0u) == Decision::Deny);

    Report audit_report;
    CHECK(run_audit(parsed.table, make_baseline_policy(), audit_report));
    CHECK(!audit_report.has_error());
}

static void test_subregion_mask_exposes_tail() {
    RegisterSnapshot snapshot = make_baseline_snapshot();
    // Region 0 becomes permissive so a disabled subregion visibly falls back
    // to the default policy and leaks the secure region tail.
    set_region(snapshot, 0u, 0u, UINT64_C(0xFFFFFFFF),
               make_attributes(0x3u, 0u, true, true),
               make_id_access(0xFFFFu, 0xFFFFu));
    // 64 KiB TEE region split into eight 8 KiB subregions; the last one is
    // disabled, exposing 0x8000E000..0x8000FFFF.
    set_region(snapshot, 1u, UINT64_C(0x80000000), UINT64_C(0x8000FFFF),
               make_attributes(0x3u, 0x80u, true, true),
               make_id_access(0u, 0u));
    Parsed parsed = Parsed::build(snapshot);
    CHECK(!parsed.report.has_error());

    // First seven subregions stay protected by region 1.
    CHECK(parsed.table.decide(UINT64_C(0x8000DFFF), 0u,
                              SecurityState::NonSecure, AccessKind::Read,
                              3u) == Decision::Deny);
    // The disabled tail falls back to the permissive region 0.
    CHECK(parsed.table.decide(UINT64_C(0x8000E000), 0u,
                              SecurityState::NonSecure, AccessKind::Read,
                              3u) == Decision::Allow);
    CHECK(parsed.table.decide(UINT64_C(0x8000FFFF), 0u,
                              SecurityState::NonSecure, AccessKind::Write,
                              3u) == Decision::Allow);

    Report audit_report;
    AuditPolicy policy;
    policy.secure_private_ranges.push_back(
        AddressRange{UINT64_C(0x80000000), UINT64_C(0x80010000)});
    run_audit(parsed.table, policy, audit_report);
    CHECK(audit_report.has_code("SECURE_RANGE_LEAK"));
}

static void test_subregion_size_rejected() {
    // 16 KiB region cannot host eight equal 4 KiB subregions.
    RegisterSnapshot snapshot = make_baseline_snapshot();
    set_region(snapshot, 1u, UINT64_C(0x80000000), UINT64_C(0x80003FFF),
               make_attributes(0x3u, 0x01u, true, true),
               make_id_access(0u, 0u));
    Report report;
    TzcModel model = parse_snapshot(snapshot, report);
    CHECK(report.has_code("REGION_SUBREGION_SIZE"));

    // 40 KiB (10 pages) is not a multiple of eight pages.
    snapshot = make_baseline_snapshot();
    set_region(snapshot, 1u, UINT64_C(0x80000000), UINT64_C(0x80009FFF),
               make_attributes(0x3u, 0x01u, true, true),
               make_id_access(0u, 0u));
    report = Report();
    model = parse_snapshot(snapshot, report);
    CHECK(report.has_code("REGION_SUBREGION_SIZE"));
}

static void test_region_overlap_conflict() {
    RegisterSnapshot snapshot = make_baseline_snapshot();
    set_region(snapshot, 4u, UINT64_C(0x80004000), UINT64_C(0x8000BFFF),
               make_attributes(0x3u, 0u, true, true),
               make_id_access(0xFFFFu, 0xFFFFu));
    Parsed parsed = Parsed::build(snapshot);
    CHECK(parsed.report.has_code("REGION_OVERLAP_CONFLICT"));
    CHECK(parsed.table.has_conflict());

    // The overlapping address resolves to the undefined conflict decision.
    CHECK(parsed.table.decide(UINT64_C(0x80005000), 0u,
                              SecurityState::NonSecure, AccessKind::Read,
                              1u) == Decision::Conflict);
    // Addresses outside the overlap still resolve to a single region.
    CHECK(parsed.table.decide(UINT64_C(0x80001000), 0u,
                              SecurityState::NonSecure, AccessKind::Read,
                              1u) == Decision::Deny);

    Report audit_report;
    run_audit(parsed.table, make_baseline_policy(), audit_report);
    CHECK(audit_report.has_code("REGION_OVERLAP_CONFLICT"));
}

static void test_nsaid_mask_overprivilege() {
    RegisterSnapshot snapshot = make_baseline_snapshot();
    // Firmware region must be read-only, but the write matrix grants NSAID 2.
    set_region(snapshot, 3u, UINT64_C(0x82000000), UINT64_C(0x8200FFFF),
               make_attributes(0x3u, 0u, true, true),
               make_id_access(0xFFFFu, uint16_t{1u} << 2));
    Parsed parsed = Parsed::build(snapshot);
    CHECK(!parsed.report.has_error());
    CHECK(parsed.table.decide(UINT64_C(0x82001000), 0u,
                              SecurityState::NonSecure, AccessKind::Write,
                              2u) == Decision::Allow);

    AuditPolicy policy;
    NsaidPolicy dma2;
    dma2.nsaid = 2u;
    dma2.read_only_ranges.push_back(
        AddressRange{UINT64_C(0x82000000), UINT64_C(0x82010000)});
    policy.nsaid_policies.push_back(dma2);
    Report audit_report;
    run_audit(parsed.table, policy, audit_report);
    CHECK(audit_report.has_code("FIRMWARE_WRITE_ALLOWED"));
}

static void test_exclusive_buffer_cross_access() {
    RegisterSnapshot snapshot = make_baseline_snapshot();
    // NSAID 1 is granted read access to a buffer exclusively owned by
    // NSAID 2: a cross-master privilege violation.
    set_region(snapshot, 5u, UINT64_C(0x83000000), UINT64_C(0x83000FFF),
               make_attributes(0x3u, 0u, true, true),
               make_id_access(uint16_t{1u} << 1, uint16_t{1u} << 2));
    Parsed parsed = Parsed::build(snapshot);

    AuditPolicy policy;
    NsaidPolicy dma2;
    dma2.nsaid = 2u;
    dma2.exclusive_buffers.push_back(
        AddressRange{UINT64_C(0x83000000), UINT64_C(0x83001000)});
    policy.nsaid_policies.push_back(dma2);
    Report audit_report;
    run_audit(parsed.table, policy, audit_report);
    CHECK(audit_report.has_code("BUFFER_CROSS_ACCESS"));

    // Remove the offending grant: the audit must then pass.
    set_region(snapshot, 5u, UINT64_C(0x83000000), UINT64_C(0x83000FFF),
               make_attributes(0x3u, 0u, true, true),
               make_id_access(uint16_t{1u} << 2, uint16_t{1u} << 2));
    Parsed fixed = Parsed::build(snapshot);
    Report fixed_report;
    AuditPolicy fixed_policy;
    fixed_policy.nsaid_policies.push_back(dma2);
    run_audit(fixed.table, fixed_policy, fixed_report);
    CHECK(!fixed_report.has_error());
}

static void test_gate_keeper_closed() {
    RegisterSnapshot snapshot = make_baseline_snapshot();
    // Only filter 0 gates are open; filter 1 read/write paths are shut.
    snapshot.gate_keeper = uint32_t{1u} | (uint32_t{1u} << 16);
    Parsed parsed = Parsed::build(snapshot);
    CHECK(!parsed.report.has_error());

    // Filter 0 still serves traffic...
    CHECK(parsed.table.decide(UINT64_C(0x81000000), 0u,
                              SecurityState::NonSecure, AccessKind::Read,
                              1u) == Decision::Allow);
    // ...while filter 1 fails closed for every transaction.
    CHECK(parsed.table.decide(UINT64_C(0x81000000), 1u,
                              SecurityState::NonSecure, AccessKind::Read,
                              1u) == Decision::Deny);
    CHECK(parsed.table.decide(UINT64_C(0x81000000), 1u,
                              SecurityState::NonSecure, AccessKind::Write,
                              1u) == Decision::Deny);

    Report audit_report;
    run_audit(parsed.table, make_baseline_policy(), audit_report);
    CHECK(audit_report.has_code("GATE_READ_CLOSED"));
    CHECK(audit_report.has_code("GATE_WRITE_CLOSED"));
}

static void test_filter_enable_omitted() {
    RegisterSnapshot snapshot = make_baseline_snapshot();
    // Region 1 only enables filter 0, leaving filter 1 unprotected.
    set_region(snapshot, 1u, UINT64_C(0x80000000), UINT64_C(0x80007FFF),
               make_attributes(0x1u, 0u, true, true),
               make_id_access(0u, 0u));
    Parsed parsed = Parsed::build(snapshot);

    // Region 1 is inactive on filter 1, so the address falls back to
    // region 0 instead of being protected by the intended secure region.
    CHECK(!parsed.model.regions[1].active_on_filter(1u));
    const Segment &segment =
        parsed.table.segment_at(UINT64_C(0x80001000));
    CHECK(segment.hit_masks[1u] == 0u);
    CHECK(segment.hit_masks[0u] == uint16_t{1u} << 1);

    Report audit_report;
    run_audit(parsed.table, make_baseline_policy(), audit_report);
    CHECK(audit_report.has_code("REGION_FILTER_OMITTED"));
}

static void test_address_wrap_and_alignment() {
    RegisterSnapshot snapshot = make_baseline_snapshot();
    // top below base encodes a 64-bit wrap and must be rejected.
    set_region(snapshot, 1u, UINT64_C(0xFFFFFFFFFFFFF000),
               UINT64_C(0x0000000000000FFF),
               make_attributes(0x3u, 0u, true, true),
               make_id_access(0u, 0u));
    Report report;
    TzcModel model = parse_snapshot(snapshot, report);
    CHECK(report.has_code("REGION_SIZE_WRAP"));

    // Misaligned base (low 12 bits != 0).
    snapshot = make_baseline_snapshot();
    set_region(snapshot, 1u, UINT64_C(0x80000100), UINT64_C(0x80007FFF),
               make_attributes(0x3u, 0u, true, true),
               make_id_access(0u, 0u));
    report = Report();
    model = parse_snapshot(snapshot, report);
    CHECK(report.has_code("REGION_BASE_ALIGNMENT"));

    // Misaligned top (low 12 bits != 0xFFF).
    snapshot = make_baseline_snapshot();
    set_region(snapshot, 1u, UINT64_C(0x80000000), UINT64_C(0x80007000),
               make_attributes(0x3u, 0u, true, true),
               make_id_access(0u, 0u));
    report = Report();
    model = parse_snapshot(snapshot, report);
    CHECK(report.has_code("REGION_TOP_ALIGNMENT"));

    // Region above the configured space: a 24-bit space tops out at
    // 0x00FFFFFF, so this region cannot fit and must be rejected.
    snapshot = make_baseline_snapshot();
    snapshot.build_config = make_build_config(24u, 2u);
    set_region(snapshot, 0u, 0u, UINT64_C(0x00FFFFFF),
               make_attributes(0x3u, 0u, true, true),
               make_id_access(0u, 0u));
    set_region(snapshot, 1u, UINT64_C(0x01000000), UINT64_C(0x01000FFF),
               make_attributes(0x3u, 0u, true, true),
               make_id_access(0u, 0u));
    report = Report();
    model = parse_snapshot(snapshot, report);
    CHECK(report.has_code("REGION_OUT_OF_RANGE"));
}

static void test_region0_constraints() {
    RegisterSnapshot snapshot = make_baseline_snapshot();
    set_region(snapshot, 0u, 0u, UINT64_C(0x7FFFFFFF),
               make_attributes(0x3u, 0u, true, true),
               make_id_access(0u, 0u));
    Report report;
    TzcModel model = parse_snapshot(snapshot, report);
    CHECK(report.has_code("REGION0_FULL_SPACE"));

    // Region 0 must never use subregion disable.
    snapshot = make_baseline_snapshot();
    set_region(snapshot, 0u, 0u, UINT64_C(0xFFFFFFFF),
               make_attributes(0x3u, 0x01u, true, true),
               make_id_access(0u, 0u));
    report = Report();
    model = parse_snapshot(snapshot, report);
    CHECK(report.has_code("REGION0_SUBREGION_USED"));

    // Region 0 must enable every implemented filter.
    snapshot = make_baseline_snapshot();
    set_region(snapshot, 0u, 0u, UINT64_C(0xFFFFFFFF),
               make_attributes(0x1u, 0u, true, true),
               make_id_access(0u, 0u));
    report = Report();
    model = parse_snapshot(snapshot, report);
    CHECK(report.has_code("REGION0_FILTER_ENABLE"));
}

static void test_64bit_address_space() {
    RegisterSnapshot snapshot;
    snapshot.build_config = make_build_config(64u, 1u);
    snapshot.gate_keeper = make_gate_keeper(1u);

    // Region 0 covers the entire 64-bit space without arithmetic overflow.
    set_region(snapshot, 0u, 0u, UINT64_MAX,
               make_attributes(0x1u, 0u, true, true),
               make_id_access(0u, 0u));
    // Highest 4 KiB page of the 64-bit space.
    set_region(snapshot, 1u, UINT64_C(0xFFFFFFFFFFFFF000), UINT64_MAX,
               make_attributes(0x1u, 0u, true, true),
               make_id_access(0xFFFFu, 0xFFFFu));

    Parsed parsed = Parsed::build(snapshot);
    CHECK(!parsed.report.has_error());
    CHECK(parsed.model.space_top() == UINT64_MAX);
    CHECK(parsed.table.decide(UINT64_MAX, 0u, SecurityState::NonSecure,
                              AccessKind::Read, 5u) == Decision::Allow);
    CHECK(parsed.table.decide(UINT64_C(0xFFFFFFFFFFFFEFFF), 0u,
                              SecurityState::NonSecure, AccessKind::Read,
                              5u) == Decision::Deny);
}

static void test_segment_boundary_precision() {
    Parsed parsed = Parsed::build(make_baseline_snapshot());
    // First and last addresses of the 32 KiB secure region both belong to it.
    const Segment &first =
        parsed.table.segment_at(UINT64_C(0x80000000));
    const Segment &last =
        parsed.table.segment_at(UINT64_C(0x80007FFF));
    CHECK(first.start == UINT64_C(0x80000000));
    CHECK(last.end == UINT64_C(0x80007FFF));
    // The byte immediately after the region is a different segment.
    const Segment &after =
        parsed.table.segment_at(UINT64_C(0x80008000));
    CHECK(after.start == UINT64_C(0x80008000));
}

static void test_build_config_and_no_gate_keeper() {
    RegisterSnapshot snapshot = make_baseline_snapshot();
    // No gate keeper and a speculation-control unit present.
    snapshot.build_config = make_build_config(36u, 3u, false, true);
    snapshot.speculation_ctrl = 0x1u;
    snapshot.gate_keeper = 0u;
    // Region 0 must enable all three filters for this build configuration.
    set_region(snapshot, 0u, 0u, UINT64_C(0xFFFFFFFFF),
               make_attributes(0x7u, 0u, true, true),
               make_id_access(0xFFFFu, 0xFFFFu));

    Report report;
    TzcModel model = parse_snapshot(snapshot, report);
    CHECK(!report.has_error());
    CHECK(model.address_width == 36u);
    CHECK(model.filter_count == 3u);
    CHECK(!model.gate_keeper_present);
    CHECK(model.speculation_ctrl_present);
    CHECK(model.speculation_ctrl == 0x1u);

    // Without a gate keeper the gates are treated as permanently open, so
    // the permissive region 0 still serves traffic on every filter.
    PermissionTable table = PermissionTable::build(model, report);
    CHECK(model.gate_read_open(2u));
    CHECK(model.gate_write_open(2u));
    CHECK(table.decide(UINT64_C(0x1000), 2u, SecurityState::NonSecure,
                       AccessKind::Read, 4u) == Decision::Allow);

    // An unsupported address width is reported rather than silently used.
    snapshot.build_config = make_build_config(8u, 1u);
    Report bad_report;
    TzcModel bad_model = parse_snapshot(snapshot, bad_report);
    CHECK(bad_report.has_code("BUILD_CONFIG_INVALID"));
    (void)bad_model;
}

int main() {
    g_tests.emplace_back("legal region 0..8 division",
                         test_legal_full_division);
    g_tests.emplace_back("subregion mask exposes secure tail",
                         test_subregion_mask_exposes_tail);
    g_tests.emplace_back("subregion size constraints",
                         test_subregion_size_rejected);
    g_tests.emplace_back("region overlap conflict",
                         test_region_overlap_conflict);
    g_tests.emplace_back("nsaid read/write mask overprivilege",
                         test_nsaid_mask_overprivilege);
    g_tests.emplace_back("exclusive buffer cross access",
                         test_exclusive_buffer_cross_access);
    g_tests.emplace_back("gate keeper channel closed",
                         test_gate_keeper_closed);
    g_tests.emplace_back("filter enable omitted",
                         test_filter_enable_omitted);
    g_tests.emplace_back("wrap and alignment errors",
                         test_address_wrap_and_alignment);
    g_tests.emplace_back("region 0 constraints", test_region0_constraints);
    g_tests.emplace_back("64-bit address space", test_64bit_address_space);
    g_tests.emplace_back("segment boundary precision",
                         test_segment_boundary_precision);
    g_tests.emplace_back("build config and gate-keeper absence",
                         test_build_config_and_no_gate_keeper);

    for (const auto &entry : g_tests) {
        const int before = g_failures;
        entry.second();
        std::cout << (g_failures == before ? "[PASS] " : "[FAIL] ")
                  << entry.first << '\n';
    }
    std::cout << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
