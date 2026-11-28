#include "sev_snp_audit/sev_snp_audit.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace sev_snp_audit;

namespace {

int g_failed_checks = 0;

void check(bool condition, const std::string& name) {
    if (condition) {
        std::cout << "[ PASS ] " << name << '\n';
    } else {
        std::cout << "[ FAIL ] " << name << '\n';
        ++g_failed_checks;
    }
}

bool contains_code(const AuditReport& report, AuditCode code) {
    for (const AuditIssue& issue : report.issues()) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

std::array<std::uint8_t, kRmpEntrySize> encode_entry(
    const RmpEntry& entry) {
    std::array<std::uint8_t, kRmpEntrySize> raw{};
    std::uint16_t flags = 0U;
    if (entry.assigned) {
        flags |= 0x0001U;
    }
    if (entry.page_size == PageSize::TwoM) {
        flags |= 0x0002U;
    }
    if (entry.immutable) {
        flags |= 0x0004U;
    }
    if (entry.validated) {
        flags |= 0x0008U;
    }
    if (entry.vmsa) {
        flags |= 0x0010U;
    }

    raw[0] = static_cast<std::uint8_t>(flags & 0xFFU);
    raw[1] = static_cast<std::uint8_t>(flags >> 8);
    raw[2] = static_cast<std::uint8_t>(entry.asid & 0xFFU);
    raw[3] = static_cast<std::uint8_t>((entry.asid >> 8) & 0xFFU);
    raw[4] = entry.vmpl[0].raw;
    raw[5] = entry.vmpl[1].raw;
    raw[6] = static_cast<std::uint8_t>((entry.asid >> 16) & 0x0FU);

    const std::uint64_t gpa_frame = entry.gpa / kPageSize4K;
    for (std::size_t byte_index = 0U; byte_index < sizeof(std::uint64_t);
         ++byte_index) {
        raw[8U + byte_index] = static_cast<std::uint8_t>(
            gpa_frame >> static_cast<unsigned int>(byte_index * 8U));
    }
    raw[14] = entry.vmpl[2].raw;
    raw[15] = entry.vmpl[3].raw;
    return raw;
}

RmpEntry make_entry(std::uint32_t asid, std::uint64_t gpa,
                    PageSize page_size = PageSize::FourK,
                    bool validated = true) {
    RmpEntry entry;
    entry.assigned = true;
    entry.page_size = page_size;
    entry.validated = validated;
    entry.asid = asid;
    entry.gpa = gpa;
    entry.vmpl[0].raw = kPermissionRead | kPermissionWrite |
                        kPermissionUserExecute |
                        kPermissionSupervisorExecute;
    entry.vmpl[1].raw = kPermissionRead;
    entry.vmpl[2].raw = kPermissionRead;
    entry.vmpl[3].raw = kPermissionRead;
    return entry;
}

RmpTable make_table(const std::vector<RmpEntry>& entries,
                    std::uint64_t base_spa = 0U) {
    std::vector<std::uint8_t> raw(entries.size() * kRmpEntrySize);
    for (std::size_t index = 0U; index < entries.size(); ++index) {
        const std::array<std::uint8_t, kRmpEntrySize> encoded =
            encode_entry(entries[index]);
        for (std::size_t byte_index = 0U; byte_index < kRmpEntrySize;
             ++byte_index) {
            raw[(index * kRmpEntrySize) + byte_index] =
                encoded[byte_index];
        }
    }

    RmpTable table;
    const AuditReport parse_report =
        parse_rmp_table(raw.data(), raw.size(), base_spa, table);
    check(parse_report.ok(), "test RMP table parses");
    return table;
}

RmpTable make_two_megabyte_table(bool split, bool stale_validated,
                                 std::uint32_t attacker_asid = 2U) {
    std::vector<RmpEntry> entries(kEntriesPer2MPage);
    entries[0] = make_entry(1U, 0U, PageSize::TwoM);

    if (split) {
        RmpEntry stale_child;
        stale_child.validated = stale_validated;
        stale_child.asid = stale_validated ? 1U : 0U;
        stale_child.gpa = stale_validated ? kPageSize4K : 0U;
        entries[1] = stale_child;

        if (!stale_validated && attacker_asid != 0U) {
            entries[2] = make_entry(attacker_asid, 2U * kPageSize4K);
        }
    }
    return make_table(entries);
}

NptMapping make_npt(std::uint32_t asid, std::uint64_t gpa,
                    std::uint64_t spa, bool writable = false,
                    bool vmsa_mapping = false,
                    PageSize page_size = PageSize::FourK) {
    NptMapping mapping;
    mapping.asid = asid;
    mapping.gpa = gpa;
    mapping.spa = spa;
    mapping.page_size = page_size;
    mapping.confidential = true;
    mapping.writable = writable;
    mapping.vmsa_mapping = vmsa_mapping;
    return mapping;
}

void test_raw_parsing_and_reserved_bits() {
    RmpEntry source = make_entry(7U, 0x1234000ULL);
    source.immutable = true;
    source.vmpl[2].raw = kPermissionRead | kPermissionShadowStack;
    std::array<std::uint8_t, kRmpEntrySize> raw = encode_entry(source);

    RmpEntry parsed;
    AuditReport report = parse_rmp_entry(raw.data(), raw.size(), parsed);
    check(report.ok() && parsed.assigned && parsed.immutable &&
              parsed.validated && parsed.asid == 7U &&
              parsed.gpa == 0x1234000ULL &&
              parsed.vmpl[2].shadow_stack(),
          "128-bit RMP entry parses all fields");

    RmpEntry high_asid_source = make_entry(0xFFFFFU, 0U);
    high_asid_source.vmpl[0].raw = kPermissionRead;
    raw = encode_entry(high_asid_source);
    report = parse_rmp_entry(raw.data(), raw.size(), parsed);
    check(report.ok() && parsed.asid == 0xFFFFFU && parsed.vmpl[0].read(),
          "20-bit ASID and packed VMPL0 permissions parse");

    raw[1] = static_cast<std::uint8_t>(raw[1] | 0x80U);
    report = parse_rmp_entry(raw.data(), raw.size(), parsed);
    check(contains_code(report, AuditCode::ReservedBitSet),
          "reserved RMP bit is rejected");
}

void test_two_megabyte_split_residue() {
    const RmpTable clean = make_two_megabyte_table(false, false);
    check(audit_rmp_table(clean).ok(),
          "valid 2 MiB RMP main entry and zeroed children pass");

    const RmpTable stale = make_two_megabyte_table(true, true);
    const AuditReport stale_report = audit_rmp_table(stale);
    check(contains_code(stale_report,
                        AuditCode::LargePageChildStaleValidated),
          "2 MiB split child stale Validated state is rejected");

    const RmpTable preempted = make_two_megabyte_table(true, false, 2U);
    const AuditReport preempted_report = audit_rmp_table(preempted);
    check(contains_code(preempted_report,
                        AuditCode::LargePageChildOccupied),
          "2 MiB child preempted by another ASID is rejected");

    std::vector<RmpEntry> misaligned_entries(kEntriesPer2MPage);
    misaligned_entries[0] =
        make_entry(1U, kPageSize4K, PageSize::TwoM);
    const RmpTable misaligned_table = make_table(misaligned_entries);
    check(contains_code(audit_rmp_table(misaligned_table),
                        AuditCode::LargePageNotAligned),
          "2 MiB RMP main entry with 4 KiB GPA is rejected");
}

void test_npt_gpa_mismatch() {
    const RmpTable table = make_table({make_entry(1U, 0x2000ULL)});
    const std::vector<NptMapping> mappings = {make_npt(1U, 0x1000ULL, 0U)};
    const AuditReport report = audit_npt_mappings(table, mappings);
    check(contains_code(report, AuditCode::NptGpaMismatch),
          "NPT/RMP GPA mismatch remapping attack is rejected");
}

void test_cross_asid_physical_theft() {
    const RmpTable table = make_table({make_entry(1U, 0U)});
    const std::vector<NptMapping> mappings = {make_npt(2U, 0U, 0U)};
    const AuditReport report = audit_npt_mappings(table, mappings);
    check(contains_code(report, AuditCode::NptAsidMismatch),
          "cross-ASID physical page theft is rejected");
}

void test_gpa_and_spa_aliasing() {
    const std::vector<RmpEntry> entries = {
        make_entry(1U, 0U), make_entry(1U, kPageSize4K)};
    const RmpTable table = make_table(entries);

    const std::vector<NptMapping> gpa_alias = {
        make_npt(1U, 0U, 0U), make_npt(1U, 0U, kPageSize4K)};
    check(contains_code(audit_npt_mappings(table, gpa_alias),
                        AuditCode::DuplicateGuestMapping),
          "one ASID/GPA mapped to two SPAs is rejected");

    const std::vector<NptMapping> spa_alias = {
        make_npt(1U, 0U, 0U),
        make_npt(1U, 2U * kPageSize4K, 0U)};
    check(contains_code(audit_npt_mappings(table, spa_alias),
                        AuditCode::PhysicalMappingOverlap),
          "one confidential SPA mapped by two GPAs is rejected");
}

void test_unvalidated_and_immutable_pages() {
    const RmpEntry unvalidated =
        make_entry(1U, 0U, PageSize::FourK, false);
    const RmpTable unvalidated_table = make_table({unvalidated});
    check(contains_code(
              audit_npt_mappings(unvalidated_table, {make_npt(1U, 0U, 0U)}),
              AuditCode::NptUnvalidatedPage),
          "unvalidated confidential page injection is rejected");

    RmpEntry immutable = make_entry(1U, kPageSize4K);
    immutable.immutable = true;
    const RmpTable immutable_table = make_table({immutable});
    check(contains_code(audit_npt_mappings(
                            immutable_table,
                            {make_npt(1U, kPageSize4K, 0U, true)}),
                        AuditCode::NptImmutableWritable),
          "writable immutable firmware page is rejected");
}

void test_shared_alias() {
    const RmpTable table = make_table({make_entry(1U, 0U)});
    NptMapping shared = make_npt(1U, 0U, 0U);
    shared.confidential = false;
    check(contains_code(audit_npt_mappings(table, {shared}),
                        AuditCode::SharedAliasOfPrivatePage),
          "shared alias of a private RMP page is rejected");
}

void test_vmsa_hijack() {
    RmpEntry vmsa = make_entry(1U, 0U);
    vmsa.vmsa = true;
    vmsa.vmpl[0].raw = kPermissionRead | kPermissionWrite;
    const RmpTable table = make_table({vmsa});

    check(contains_code(audit_vmpl_permissions(table),
                        AuditCode::VmsaWritable),
          "RMP VMSA write permission is rejected");
    check(contains_code(
              audit_npt_mappings(table,
                                 {make_npt(1U, 0U, 0U, true, true)}),
              AuditCode::VmsaWritable),
          "writable NPT VMSA mapping is rejected");

    RmpEntry invalid_vmsa = make_entry(1U, 0U, PageSize::FourK, false);
    invalid_vmsa.vmsa = true;
    const RmpTable invalid_table = make_table({invalid_vmsa});
    check(contains_code(audit_rmp_table(invalid_table),
                        AuditCode::VmsaNotValidated),
          "unvalidated VMSA page is rejected");
}

void test_vmpl_privilege_escalation() {
    RmpEntry code = make_entry(1U, 0U);
    code.vmpl[0].raw = kPermissionRead | kPermissionUserExecute |
                       kPermissionSupervisorExecute;
    code.vmpl[2].raw = kPermissionRead | kPermissionWrite;
    const RmpTable table = make_table({code});

    check(contains_code(audit_vmpl_permissions(table),
                        AuditCode::LowVmplCanWriteHighPrivilegeCode),
          "low VMPL write to VMPL0 code page is rejected");

    std::vector<TransitionEvent> events;
    TransitionEvent update;
    update.type = TransitionEventType::RmpUpdate;
    update.asid = 1U;
    update.spa = 0U;
    update.gpa = 0U;
    events.push_back(update);

    TransitionEvent validate;
    validate.type = TransitionEventType::Pvalidate;
    validate.asid = 1U;
    validate.spa = 0U;
    validate.gpa = 0U;
    events.push_back(validate);

    TransitionEvent adjust;
    adjust.type = TransitionEventType::RmpAdjust;
    adjust.asid = 1U;
    adjust.spa = 0U;
    adjust.gpa = 0U;
    adjust.initiating_vmpl = 2U;
    adjust.target_vmpl = 2U;
    adjust.permission_mask = kPermissionRead | kPermissionWrite;
    events.push_back(adjust);

    check(contains_code(audit_transition_log(events),
                        AuditCode::NonVmpl0PermissionEscalation),
          "non-VMPL0 RMPADJUST escalation is rejected");
}

void test_legal_and_replay_state_machine() {
    std::vector<TransitionEvent> events;

    TransitionEvent update;
    update.type = TransitionEventType::RmpUpdate;
    update.asid = 1U;
    update.spa = 0U;
    update.gpa = 0U;
    events.push_back(update);

    TransitionEvent validate;
    validate.type = TransitionEventType::Pvalidate;
    validate.asid = 1U;
    validate.spa = 0U;
    validate.gpa = 0U;
    events.push_back(validate);

    TransitionEvent adjust;
    adjust.type = TransitionEventType::RmpAdjust;
    adjust.asid = 1U;
    adjust.spa = 0U;
    adjust.gpa = 0U;
    adjust.target_vmpl = 1U;
    adjust.permission_mask = kPermissionRead;
    events.push_back(adjust);

    RmpEntry expected_entry = make_entry(1U, 0U);
    expected_entry.vmpl[0].raw = 0U;
    expected_entry.vmpl[1].raw = kPermissionRead;
    expected_entry.vmpl[2].raw = 0U;
    expected_entry.vmpl[3].raw = 0U;
    const RmpTable expected_table = make_table({expected_entry});

    check(audit_transition_log(events, &expected_table).ok(),
          "legal RMPUPDATE/PVALIDATE/RMPADJUST sequence passes");

    std::vector<TransitionEvent> reduced_permission_events = events;
    TransitionEvent non_vmpl0_reduction = adjust;
    non_vmpl0_reduction.initiating_vmpl = 2U;
    non_vmpl0_reduction.target_vmpl = 1U;
    non_vmpl0_reduction.permission_mask = 0U;
    reduced_permission_events.push_back(non_vmpl0_reduction);
    check(audit_transition_log(reduced_permission_events).ok(),
          "non-VMPL0 permission reduction is allowed");

    std::vector<TransitionEvent> recycled_events = events;
    TransitionEvent invalidate = validate;
    invalidate.validate = false;
    recycled_events.push_back(invalidate);

    TransitionEvent release = update;
    release.asid = 0U;
    recycled_events.push_back(release);

    TransitionEvent reassignment = update;
    reassignment.asid = 2U;
    reassignment.gpa = kPageSize4K;
    recycled_events.push_back(reassignment);

    check(audit_transition_log(recycled_events).ok(),
          "invalidated release and reassignment to a new ASID passes");

    std::vector<TransitionEvent> replay_events = events;
    TransitionEvent malicious_reassignment = update;
    malicious_reassignment.asid = 2U;
    replay_events.push_back(malicious_reassignment);

    check(contains_code(audit_transition_log(replay_events),
                        AuditCode::ReassignmentWithoutInvalidation),
          "reassignment without PVALIDATE invalidation is rejected");
}

void test_transition_identity_mismatch() {
    std::vector<TransitionEvent> events;

    TransitionEvent update;
    update.type = TransitionEventType::RmpUpdate;
    update.asid = 1U;
    update.spa = 0U;
    update.gpa = 0U;
    events.push_back(update);

    TransitionEvent validate = update;
    validate.type = TransitionEventType::Pvalidate;
    validate.gpa = kPageSize4K;
    events.push_back(validate);

    check(contains_code(audit_transition_log(events),
                        AuditCode::TransitionGpaMismatch),
          "PVALIDATE GPA mismatch is rejected");
}

void test_two_megabyte_npt_mapping() {
    const RmpTable table = make_two_megabyte_table(false, false);
    const std::vector<NptMapping> mappings = {
        make_npt(1U, 0U, 0U, false, false, PageSize::TwoM)};
    check(audit_npt_mappings(table, mappings).ok(),
          "matching 2 MiB NPT and RMP mapping passes");
}

}  // namespace

int main() {
    test_raw_parsing_and_reserved_bits();
    test_two_megabyte_split_residue();
    test_npt_gpa_mismatch();
    test_cross_asid_physical_theft();
    test_gpa_and_spa_aliasing();
    test_unvalidated_and_immutable_pages();
    test_shared_alias();
    test_vmsa_hijack();
    test_vmpl_privilege_escalation();
    test_legal_and_replay_state_machine();
    test_transition_identity_mismatch();
    test_two_megabyte_npt_mapping();
    return g_failed_checks == 0 ? 0 : 1;
}
