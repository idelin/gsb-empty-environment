// Unit tests for the rme_gpt verification library. No external test framework.

#include "rme_gpt/rme_gpt.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace rme_gpt;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                          \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(condition)) {                                                       \
            ++g_failures;                                                         \
            std::cerr << "  CHECK failed: " #condition " @ " << __FILE__ << ":"   \
                      << __LINE__ << '\n';                                        \
        }                                                                         \
    } while (0)

bool has_code(const Report& report, IssueCode code) {
    for (const Issue& issue : report.issues) {
        if (issue.code == code) return true;
    }
    return false;
}

const Issue* find_code(const Report& report, IssueCode code) {
    for (const Issue& issue : report.issues) {
        if (issue.code == code) return &issue;
    }
    return nullptr;
}

Geometry test_geometry() {
    Geometry geometry;
    geometry.granule = GranuleSize::KB4;
    geometry.l0_region = L0RegionSize::GiB1;
    geometry.protected_bytes = 4ULL * (1ULL << 30);  // 4 GiB PPS
    return geometry;
}

Plan valid_baseline() {
    Plan plan(test_geometry());
    plan.add_map(0x00000000ULL, 0x40000000ULL, Pas::Root,
                 MappingLevel::L0Block, MappingAttrs{}, "root-block");
    plan.add_table_range(TableRange{0x00100000ULL, 0x00100000ULL,
                                   "gpt-tables"});
    plan.add_map(0x40000000ULL, 0x40000000ULL, Pas::NonSecure,
                 MappingLevel::L0Block, MappingAttrs{}, "ns-block-slot1");
    plan.add_map(0x80000000ULL, 0x08000000ULL, Pas::Secure,
                 MappingLevel::L1Page, MappingAttrs{}, "secure-l1");
    plan.add_map(0x88000000ULL, 0x08000000ULL, Pas::Realm,
                 MappingLevel::L1Page, MappingAttrs{}, "realm-l1");
    plan.add_map(0xC0000000ULL, 0x40000000ULL, Pas::NonSecure,
                 MappingLevel::L0Block, MappingAttrs{}, "ns-block-slot3");
    return plan;
}

void test_geometry_constants() {
    CHECK(granule_bytes(GranuleSize::KB4) == 0x1000ULL);
    CHECK(granule_bytes(GranuleSize::KB16) == 0x4000ULL);
    CHECK(granule_bytes(GranuleSize::KB64) == 0x10000ULL);
    CHECK(granule_shift(GranuleSize::KB4) == 12);
    CHECK(granule_shift(GranuleSize::KB16) == 14);
    CHECK(granule_shift(GranuleSize::KB64) == 16);
    CHECK(l0_region_bytes(L0RegionSize::GiB1) == (1ULL << 30));
    CHECK(l0_region_bytes(L0RegionSize::GiB16) == (1ULL << 34));
    CHECK(l0_region_bytes(L0RegionSize::GiB64) == (1ULL << 36));
    CHECK(l0_region_bytes(L0RegionSize::GiB512) == (1ULL << 39));

    GranuleSize granule{};
    CHECK(parse_granule_size("4K", granule) && granule == GranuleSize::KB4);
    CHECK(parse_granule_size("16KiB", granule) &&
          granule == GranuleSize::KB16);
    CHECK(parse_granule_size("65536", granule) &&
          granule == GranuleSize::KB64);
    CHECK(!parse_granule_size("8K", granule));
    L0RegionSize region{};
    CHECK(parse_l0_region_size("1G", region) &&
          region == L0RegionSize::GiB1);
    CHECK(parse_l0_region_size("512GiB", region) &&
          region == L0RegionSize::GiB512);
    CHECK(!parse_l0_region_size("2G", region));

    Geometry geometry = test_geometry();
    CHECK(geometry.granule_count_per_l0() == 262144ULL);
    CHECK(geometry.l0_entry_count() == 4ULL);
    CHECK(geometry.is_valid());
    Geometry bad = geometry;
    bad.protected_bytes = 1024;
    CHECK(!bad.is_valid());
}

void test_pas_encoding_and_parsing() {
    // Architectural 2-bit GPI encoding.
    CHECK(gpi_encoding(Pas::NonSecure) == 0b00);
    CHECK(gpi_encoding(Pas::Secure) == 0b01);
    CHECK(gpi_encoding(Pas::Root) == 0b10);
    CHECK(gpi_encoding(Pas::Realm) == 0b11);
    CHECK(pas_from_gpi(0b00) == Pas::NonSecure);
    CHECK(pas_from_gpi(0b01) == Pas::Secure);
    CHECK(pas_from_gpi(0b10) == Pas::Root);
    CHECK(pas_from_gpi(0b11) == Pas::Realm);

    Pas pas{};
    CHECK(parse_pas("ROOT", pas) && pas == Pas::Root);
    CHECK(parse_pas("NS", pas) && pas == Pas::NonSecure);
    CHECK(parse_pas("non-secure", pas) && pas == Pas::NonSecure);
    CHECK(parse_pas("realm", pas) && pas == Pas::Realm);
    CHECK(parse_pas("secure", pas) && pas == Pas::Secure);
    CHECK(!parse_pas("whatever", pas));
    CHECK(std::string(pas_name(Pas::Root)) == "root");
    CHECK(std::string(principal_name(Principal::MonitorEl3)) == "monitor-el3");
}

void test_descriptor_codec() {
    const std::uint64_t block =
        descriptor::encode_l0_block(Pas::Realm);
    CHECK((block & descriptor::kTypeMask) == descriptor::kTypeL0Block);
    CHECK(((block & descriptor::kGpiMask) >> descriptor::kGpiShift) ==
          gpi_encoding(Pas::Realm));

    const std::uint64_t table = descriptor::encode_l0_table(0x12345000ULL);
    CHECK((table & descriptor::kTypeMask) == descriptor::kTypeL0Table);
    CHECK((table & descriptor::kAddressMask) == 0x12345000ULL);

    const std::uint64_t leaf = descriptor::encode_l1_granule(Pas::Secure);
    CHECK((leaf & descriptor::kTypeMask) == descriptor::kTypeL1Granule);

    descriptor::Decoded decoded{};
    CHECK(descriptor::decode(block, decoded));
    CHECK(decoded.type == descriptor::kTypeL0Block);
    CHECK(decoded.pas == Pas::Realm);
    CHECK(descriptor::decode(table, decoded));
    CHECK(decoded.type == descriptor::kTypeL0Table);
    CHECK(decoded.address == 0x12345000ULL);
    CHECK(std::string(descriptor::type_name(descriptor::kTypeL1Granule)) ==
          "l1-granule");
}

void test_valid_baseline_passes() {
    Verifier verifier(Policy::rme_default());
    Report report = verifier.verify(valid_baseline());
    if (!report.ok()) {
        std::cout << report.format_text();
    }
    CHECK(report.ok());
    CHECK(report.error_count() == 0);
    CHECK(report.descriptor_count == 5);
}

void test_domain_overlap() {
    Plan plan = test_geometry();
    plan.add_map(0x80000000ULL, 0x1000000ULL, Pas::Secure,
                 MappingLevel::L1Page, MappingAttrs{}, "secure");
    plan.add_map(0x80001000ULL, 0x1000ULL, Pas::Realm,
                 MappingLevel::L1Page, MappingAttrs{}, "realm");
    Report report = Verifier().verify(plan);
    CHECK(!report.ok());
    CHECK(has_code(report, IssueCode::DomainOverlap));
    CHECK(!has_code(report, IssueCode::CrossLevelAlias));
    const Issue* issue = find_code(report, IssueCode::DomainOverlap);
    CHECK(issue != nullptr);
    if (issue) {
        CHECK(issue->has_pas_pair);
        CHECK((issue->pas_a == Pas::Secure && issue->pas_b == Pas::Realm) ||
              (issue->pas_a == Pas::Realm && issue->pas_b == Pas::Secure));
        CHECK(issue->address == 0x80001000ULL);
        CHECK(issue->end == 0x80002000ULL);
        CHECK(!issue->where_a.empty() && !issue->where_b.empty());
    }
}

void test_cross_level_alias() {
    Plan plan = test_geometry();
    plan.add_map(0x00000000ULL, 0x40000000ULL, Pas::Root,
                 MappingLevel::L0Block, MappingAttrs{}, "root-l0-block");
    plan.add_map(0x00100000ULL, 0x1000ULL, Pas::Realm,
                 MappingLevel::L1Page, MappingAttrs{}, "realm-l1-page");
    Report report = Verifier().verify(plan);
    CHECK(!report.ok());
    CHECK(has_code(report, IssueCode::CrossLevelAlias));
    const Issue* issue = find_code(report, IssueCode::CrossLevelAlias);
    CHECK(issue != nullptr);
    if (issue) {
        CHECK(issue->address == 0x00100000ULL);
        CHECK(issue->pas_b != issue->pas_a);
    }
}

void test_same_pas_cross_level_is_hierarchy_conflict() {
    Plan plan = test_geometry();
    plan.add_map(0x00000000ULL, 0x40000000ULL, Pas::Root,
                 MappingLevel::L0Block, MappingAttrs{}, "root-block");
    plan.add_map(0x00200000ULL, 0x1000ULL, Pas::Root,
                 MappingLevel::L1Page, MappingAttrs{}, "root-page");
    Report report = Verifier().verify(plan);
    CHECK(!report.ok());
    CHECK(has_code(report, IssueCode::HierarchyConflict));
    CHECK(!has_code(report, IssueCode::CrossLevelAlias));
}

void test_duplicate_same_pas_policy() {
    auto make_plan = [] {
        Plan plan = test_geometry();
        plan.add_map(0x40000000ULL, 0x100000ULL, Pas::NonSecure,
                     MappingLevel::L1Page, MappingAttrs{}, "ns-a");
        plan.add_map(0x40001000ULL, 0x1000ULL, Pas::NonSecure,
                     MappingLevel::L1Page, MappingAttrs{}, "ns-b");
        return plan;
    };

    Report strict = Verifier(Policy::rme_default()).verify(make_plan());
    CHECK(!strict.ok());
    CHECK(has_code(strict, IssueCode::DuplicateMapping));

    Policy permissive = Policy::rme_default();
    permissive.strict_uniqueness = false;
    Report relaxed = Verifier(permissive).verify(make_plan());
    CHECK(relaxed.ok());  // Duplicate downgraded to warning
    CHECK(has_code(relaxed, IssueCode::DuplicateMapping));
    CHECK(relaxed.warning_count() >= 1);
}

void test_alignment_bounds_and_invalid_region() {
    Plan misaligned = test_geometry();
    misaligned.add_map(0x1001ULL, 0x1000ULL, Pas::NonSecure,
                       MappingLevel::L1Page);
    Report r1 = Verifier().verify(misaligned);
    CHECK(!r1.ok());
    CHECK(has_code(r1, IssueCode::AlignmentError));

    Plan bad_size = test_geometry();
    bad_size.add_map(0x1000ULL, 0x1001ULL, Pas::NonSecure,
                     MappingLevel::L1Page);
    Report r2 = Verifier().verify(bad_size);
    CHECK(has_code(r2, IssueCode::AlignmentError));

    Plan out_of_range = test_geometry();
    out_of_range.add_map(0xFFFFFF00ULL, 0x10000ULL, Pas::NonSecure,
                         MappingLevel::L1Page);
    Report r3 = Verifier().verify(out_of_range);
    CHECK(has_code(r3, IssueCode::RangeError));

    Plan zero_size = test_geometry();
    zero_size.add_map(0x1000ULL, 0, Pas::NonSecure);
    Report r4 = Verifier().verify(zero_size);
    CHECK(has_code(r4, IssueCode::InvalidRegion));

    Geometry bad_geo = test_geometry();
    bad_geo.l0_region = L0RegionSize::GiB512;
    bad_geo.protected_bytes = 1ULL << 30;
    Plan bad_geo_plan(bad_geo);
    bad_geo_plan.add_map(0, 0x1000, Pas::Root);
    Report r5 = Verifier().verify(bad_geo_plan);
    CHECK(has_code(r5, IssueCode::GeometryError));
}

void test_attribute_conflicts() {
    Plan plan = test_geometry();
    MappingAttrs ro{MemoryType::Normal, AccessMode::ReadOnly, true, true};
    MappingAttrs rw{MemoryType::Normal, AccessMode::ReadWrite, true, true};
    plan.add_map(0x80000000ULL, 0x100000ULL, Pas::Secure,
                 MappingLevel::L1Page, ro, "secure-ro");
    plan.add_map(0x80000000ULL, 0x100000ULL, Pas::Secure,
                 MappingLevel::L1Page, rw, "secure-rw");
    Report report = Verifier().verify(plan);
    CHECK(has_code(report, IssueCode::AttributeConflict));
    CHECK(has_code(report, IssueCode::DuplicateMapping));

    Plan device_exec = test_geometry();
    MappingAttrs device_exec_attrs{MemoryType::Device, AccessMode::ReadWrite,
                                  true, true};
    device_exec.add_map(0x90000000ULL, 0x1000ULL, Pas::NonSecure,
                        MappingLevel::L1Page, device_exec_attrs,
                        "device-exec");
    Report r2 = Verifier().verify(device_exec);
    CHECK(has_code(r2, IssueCode::AttributePolicyViolation));

    Plan device_xn = test_geometry();
    MappingAttrs device_xn_attrs{MemoryType::Device, AccessMode::ReadWrite,
                                 false, false};
    device_xn.add_map(0x90000000ULL, 0x1000ULL, Pas::NonSecure,
                      MappingLevel::L1Page, device_xn_attrs, "device-xn");
    Report r3 = Verifier().verify(device_xn);
    CHECK(!has_code(r3, IssueCode::AttributePolicyViolation));
    CHECK(r3.ok());
}

void test_table_memory_root_rule() {
    // Table memory with no covering mapping.
    Plan uncovered = test_geometry();
    uncovered.add_table_range(TableRange{0x100000ULL, 0x100000ULL, "l1"});
    uncovered.add_map(0x40000000ULL, 0x40000000ULL, Pas::NonSecure,
                      MappingLevel::L0Block, MappingAttrs{}, "ns");
    Report r1 = Verifier().verify(uncovered);
    CHECK(has_code(r1, IssueCode::TableMemoryViolation));

    // Table memory aliased by a Non-secure mapping.
    Plan aliased = test_geometry();
    aliased.add_table_range(TableRange{0x40100000ULL, 0x100000ULL, "l1"});
    aliased.add_map(0x40000000ULL, 0x40000000ULL, Pas::NonSecure,
                    MappingLevel::L0Block, MappingAttrs{}, "ns-block");
    Report r2 = Verifier().verify(aliased);
    const Issue* issue = find_code(r2, IssueCode::TableMemoryViolation);
    CHECK(issue != nullptr);
    if (issue) CHECK(issue->has_pas_pair);

    // Table memory inside a Root block: accepted.
    Plan good = valid_baseline();
    Report r3 = Verifier().verify(good);
    CHECK(!has_code(r3, IssueCode::TableMemoryViolation));
    CHECK(r3.ok());
}

TableImage build_valid_image() {
    TableImage image;
    image.geometry = test_geometry();
    image.l0_base = 0x00100000ULL;
    image.l0_slots.resize(4);

    image.l0_slots[0].kind = L0Slot::Kind::Block;
    image.l0_slots[0].block_pas = Pas::Root;
    image.l0_slots[0].origin = "slot0-root";

    L1Table table;
    table.base = 0x00200000ULL;  // 128-byte aligned for 16 entries * 8
    table.origin = "l1-slot1";
    table.leaf.resize(16);
    table.leaf[0] = L1Leaf{Pas::Secure, MappingAttrs{}, 0, false};
    table.leaf[1] = L1Leaf{Pas::Realm, MappingAttrs{}, 0, false};
    image.l1_tables.push_back(std::move(table));

    image.l0_slots[1].kind = L0Slot::Kind::Table;
    image.l0_slots[1].l1_index = 0;
    image.l0_slots[1].origin = "slot1-fine";

    image.l0_slots[2].kind = L0Slot::Kind::Block;
    image.l0_slots[2].block_pas = Pas::NonSecure;
    image.l0_slots[3].kind = L0Slot::Kind::Block;
    image.l0_slots[3].block_pas = Pas::NonSecure;
    return image;
}

void test_structured_image_valid_walk() {
    Report report = Verifier().verify(build_valid_image());
    if (!report.ok()) std::cout << report.format_text();
    CHECK(report.ok());
    CHECK(!has_code(report, IssueCode::StructuralError));
    CHECK(!has_code(report, IssueCode::TableMemoryViolation));
    // Leaf 0 at slot1 region base 1GiB + 0 = 0x40000000 Secure.
    // Leaf 1 at 0x40001000 Realm: disjoint granules.
}

void test_structured_image_errors() {
    TableImage missing = build_valid_image();
    missing.l0_slots[1].l1_index = 99;
    Report r1 = Verifier().verify(missing);
    CHECK(has_code(r1, IssueCode::StructuralError));

    TableImage bad_align = build_valid_image();
    bad_align.l1_tables[0].base = 0x00100040ULL;  // 64 mod 128: misaligned
    Report r2 = Verifier().verify(bad_align);
    CHECK(has_code(r2, IssueCode::StructuralError));

    TableImage empty_l1 = build_valid_image();
    empty_l1.l1_tables[0].leaf.clear();
    Report r3 = Verifier().verify(empty_l1);
    CHECK(has_code(r3, IssueCode::StructuralError));

    TableImage shared = build_valid_image();
    shared.l0_slots[2].kind = L0Slot::Kind::Table;
    shared.l0_slots[2].l1_index = 0;  // Same L1 as slot1
    Report r4 = Verifier().verify(shared);
    CHECK(has_code(r4, IssueCode::HierarchyConflict));

    TableImage raw_mismatch = build_valid_image();
    raw_mismatch.l0_slots[0].has_raw = true;
    raw_mismatch.l0_slots[0].raw = descriptor::encode_l0_table(0x100000ULL);
    Report r5 = Verifier().verify(raw_mismatch);
    CHECK(has_code(r5, IssueCode::InvalidDescriptor));

    TableImage raw_ok = build_valid_image();
    raw_ok.l0_slots[0].has_raw = true;
    raw_ok.l0_slots[0].raw = descriptor::encode_l0_block(Pas::Root);
    raw_ok.l1_tables[0].leaf[0]->has_raw = true;
    raw_ok.l1_tables[0].leaf[0]->raw =
        descriptor::encode_l1_granule(Pas::Secure);
    Report r6 = Verifier().verify(raw_ok);
    CHECK(r6.ok());
}

void test_authorization_policy() {
    Plan active = test_geometry();
    active.add_map(0x00000000ULL, 0x40000000ULL, Pas::Root,
                   MappingLevel::L0Block, MappingAttrs{}, "root");
    Region request;
    request.base = 0x80000000ULL;
    request.size = 0x1000ULL;
    request.pas = Pas::NonSecure;
    request.level = MappingLevel::L1Page;

    Report ns_caller = Verifier(Policy::rme_default())
                           .verify_submission(active, {request},
                                              Principal::NonSecureWorld);
    CHECK(!ns_caller.ok());
    CHECK(has_code(ns_caller, IssueCode::AuthorizationDenied));

    Report monitor = Verifier(Policy::rme_default())
                         .verify_submission(active, {request},
                                             Principal::MonitorEl3);
    CHECK(monitor.ok());

    Policy custom = Policy::rme_default();
    custom.allow(Principal::SecureWorld, {Pas::Secure});
    Region secure_request = request;
    secure_request.pas = Pas::Secure;
    Report secure_ok = Verifier(custom)
                            .verify_submission(active, {secure_request},
                                               Principal::SecureWorld);
    CHECK(secure_ok.ok());
    Region realm_request = request;
    realm_request.pas = Pas::Realm;
    Report realm_denied = Verifier(custom)
                               .verify_submission(active, {realm_request},
                                                  Principal::SecureWorld);
    CHECK(has_code(realm_denied, IssueCode::AuthorizationDenied));
}

void test_monitor_gate() {
    int commits = 0;
    CommitSink sink = [&commits](const Plan&, std::string&) {
        ++commits;
        return true;
    };
    MonitorGate gate(test_geometry(), Policy::rme_default(), sink);

    Decision activate = gate.activate(valid_baseline(), Principal::MonitorEl3);
    CHECK(activate.accepted);
    CHECK(commits == 1);
    CHECK(gate.has_committed());
    const std::size_t baseline_count = gate.committed().regions().size();

    Region attack;
    attack.base = 0x80001000ULL;
    attack.size = 0x1000ULL;
    attack.pas = Pas::Realm;
    attack.level = MappingLevel::L1Page;
    Decision blocked = gate.submit(attack, Principal::MonitorEl3);
    CHECK(!blocked.accepted);
    CHECK(has_code(blocked.report, IssueCode::DomainOverlap));
    CHECK(commits == 1);
    CHECK(gate.committed().regions().size() == baseline_count);

    Region valid;
    valid.base = 0x90000000ULL;
    valid.size = 0x1000ULL;
    valid.pas = Pas::Realm;
    valid.level = MappingLevel::L1Page;
    Decision accepted = gate.submit(valid, Principal::MonitorEl3);
    CHECK(accepted.accepted);
    CHECK(commits == 2);
    CHECK(gate.committed().regions().size() == baseline_count + 1);

    MonitorGate no_commit_gate(test_geometry(), Policy::rme_default(), sink);
    Decision early = no_commit_gate.submit(valid, Principal::MonitorEl3);
    CHECK(!early.accepted);
    CHECK(has_code(early.report, IssueCode::InternalError));

    int failing_commits = 0;
    CommitSink failing_sink = [&failing_commits](const Plan&,
                                                 std::string& error) {
        ++failing_commits;
        error = "hardware write failed";
        return false;
    };
    MonitorGate failing_gate(test_geometry(), Policy::rme_default(),
                            failing_sink);
    Decision failed_activation =
        failing_gate.activate(valid_baseline(), Principal::MonitorEl3);
    CHECK(!failed_activation.accepted);
    CHECK(has_code(failed_activation.report, IssueCode::InternalError));
    CHECK(!failing_gate.has_committed());
    CHECK(failing_commits == 1);
}

void test_coverage_and_empty() {
    Policy coverage_policy = Policy::rme_default();
    coverage_policy.check_full_coverage = true;
    Plan sparse = test_geometry();
    sparse.add_map(0x80000000ULL, 0x1000ULL, Pas::Secure,
                   MappingLevel::L1Page);
    Report report = Verifier(coverage_policy).verify(sparse);
    CHECK(report.ok());  // gaps are warnings
    CHECK(has_code(report, IssueCode::UncoveredGranules));

    Report empty = Verifier().verify(Plan(test_geometry()));
    CHECK(empty.ok());
    CHECK(has_code(empty, IssueCode::ConfigurationEmpty));
    CHECK(empty.warning_count() >= 1);

    Plan via_helper = test_geometry();
    via_helper.add_map(0x80000000ULL, 0x1000ULL, Pas::Secure);
    Report helper_report =
        verify_mappings(test_geometry(), via_helper.regions());
    CHECK(helper_report.ok());
}

void test_report_text() {
    Plan plan = test_geometry();
    plan.add_map(0x80000000ULL, 0x1000ULL, Pas::Secure);
    plan.add_map(0x80000000ULL, 0x1000ULL, Pas::Realm);
    Report report = Verifier().verify(plan);
    const std::string text = report.format_text();
    CHECK(text.find("BLOCKED") != std::string::npos);
    CHECK(text.find("domain-overlap") != std::string::npos);
    CHECK(text.find("PAS") != std::string::npos);
    CHECK(issue_code_from_name("cross-level-alias") ==
          IssueCode::CrossLevelAlias);
    CHECK(issue_code_from_name("uncovered-granules") ==
          IssueCode::UncoveredGranules);
    CHECK(issue_code_from_name("not-a-code") == IssueCode::None);
    CHECK(std::string(severity_name(Severity::Warning)) == "WARNING");
}

struct TestCase {
    const char* name;
    void (*fn)();
};

const TestCase kTests[] = {
    {"geometry_constants", test_geometry_constants},
    {"pas_encoding_and_parsing", test_pas_encoding_and_parsing},
    {"descriptor_codec", test_descriptor_codec},
    {"valid_baseline_passes", test_valid_baseline_passes},
    {"domain_overlap", test_domain_overlap},
    {"cross_level_alias", test_cross_level_alias},
    {"same_pas_cross_level_hierarchy", test_same_pas_cross_level_is_hierarchy_conflict},
    {"duplicate_same_pas_policy", test_duplicate_same_pas_policy},
    {"alignment_bounds_invalid", test_alignment_bounds_and_invalid_region},
    {"attribute_conflicts", test_attribute_conflicts},
    {"table_memory_root_rule", test_table_memory_root_rule},
    {"structured_image_valid_walk", test_structured_image_valid_walk},
    {"structured_image_errors", test_structured_image_errors},
    {"authorization_policy", test_authorization_policy},
    {"monitor_gate", test_monitor_gate},
    {"coverage_and_empty", test_coverage_and_empty},
    {"report_text", test_report_text},
};

}  // namespace

int main() {
    for (const TestCase& test : kTests) {
        std::cout << "[RUN] " << test.name << '\n';
        const int before = g_failures;
        test.fn();
        if (g_failures == before) {
            std::cout << "[PASS] " << test.name << '\n';
        } else {
            std::cout << "[FAIL] " << test.name << '\n';
        }
    }
    std::cout << "\nrme_gpt unit tests: " << g_checks << " checks, "
              << g_failures << " failure(s)\n";
    return g_failures == 0 ? 0 : 1;
}
