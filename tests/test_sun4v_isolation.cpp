#include "sun4v/ldom_isolation.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace sun4v::isolation;

namespace {

int g_failures = 0;

#define SUN4V_CHECK(condition)                                                \
    do {                                                                     \
        if (!(condition)) {                                                  \
            std::cerr << "CHECK failed: " << #condition << " at "            \
                      << __FILE__ << ':' << __LINE__ << '\n';                 \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

#define SUN4V_CHECK_EQ(actual, expected)                                      \
    SUN4V_CHECK((actual) == (expected))

LDomSegment segment(std::uint64_t ra_base, std::uint64_t length,
                    std::uint64_t pa_base,
                    SegmentPermissionMask permissions,
                    bool shared_read_only = false,
                    std::uint64_t page_alignment = 4096) {
    LDomSegment result;
    result.ra_base = ra_base;
    result.length = length;
    result.pa_base = pa_base;
    result.page_alignment = page_alignment;
    result.permissions = permissions;
    result.shared_read_only = shared_read_only;
    return result;
}

constexpr SegmentPermissionMask kAllPermissions =
    SegmentPermission::Read | SegmentPermission::Write |
    SegmentPermission::Execute | SegmentPermission::DmaAllow;
constexpr SegmentPermissionMask kReadOnlyExecute =
    SegmentPermission::Read | SegmentPermission::Execute;
constexpr SegmentPermissionMask kReadWrite =
    SegmentPermission::Read | SegmentPermission::Write;

MemoryAccessRequest request(std::uint32_t domain_id, std::uint64_t ra,
                            std::uint64_t size, AccessKind kind,
                            std::uint8_t asi = ASI_PRIMARY) {
    MemoryAccessRequest result;
    result.domain_id = domain_id;
    result.ra = ra;
    result.size = size;
    result.kind = kind;
    result.asi = asi;
    result.instruction_pc = 0x400000 + ra;
    result.next_instruction_pc = result.instruction_pc + 4;
    return result;
}

bool has_issue_code(const std::vector<ConfigIssue>& issues,
                    ConfigIssueCode code) {
    for (const ConfigIssue& issue : issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

void test_ra_to_pa_translation_and_interval_boundary() {
    LDom domain;
    domain.id = 7;
    domain.name = "guest-seven";
    domain.segments.push_back(
        segment(0x1000, 0x1000, 0x100000, kAllPermissions));
    domain.segments.push_back(
        segment(0x2000, 0x1000, 0x200000, kAllPermissions));

    LDomMemoryMap map(std::vector<LDom>{domain});
    SUN4V_CHECK(map.valid());

    MemoryCheckResult normal = map.check(request(7, 0x1234, 4, AccessKind::Read));
    SUN4V_CHECK(normal.allowed);
    SUN4V_CHECK(normal.mapping.has_value());
    SUN4V_CHECK_EQ(normal.mapping->pa, 0x100234ULL);
    SUN4V_CHECK_EQ(normal.mapping->pa_end_exclusive, 0x100238ULL);
    SUN4V_CHECK_EQ(normal.mapping->segment_index, 0U);

    MemoryCheckResult exact_end =
        map.check(request(7, 0x1FF8, 8, AccessKind::Read));
    SUN4V_CHECK(exact_end.allowed);
    SUN4V_CHECK_EQ(exact_end.mapping->pa, 0x100FF8ULL);

    MemoryCheckResult cross_data =
        map.check(request(7, 0x1FFC, 8, AccessKind::Write));
    SUN4V_CHECK(!cross_data.allowed);
    SUN4V_CHECK(!cross_data.mapping.has_value());
    SUN4V_CHECK(cross_data.fault.has_value());
    SUN4V_CHECK_EQ(cross_data.fault->trap,
                    TrapKind::DataAccessException);
    SUN4V_CHECK_EQ(cross_data.fault->reason,
                    FaultReason::CrossSegmentBoundary);
    SUN4V_CHECK_EQ(cross_data.fault->sfar, 0x2000ULL);
    SUN4V_CHECK_EQ(cross_data.fault->first_invalid_ra, 0x2000ULL);
    SUN4V_CHECK_EQ(cross_data.fault->requested_ra, 0x1FFCULL);

    MemoryCheckResult cross_adjacent_segment =
        map.check(request(7, 0x2FFC, 8, AccessKind::Read));
    SUN4V_CHECK(!cross_adjacent_segment.allowed);
    SUN4V_CHECK_EQ(cross_adjacent_segment.fault->reason,
                    FaultReason::CrossSegmentBoundary);
    SUN4V_CHECK_EQ(cross_adjacent_segment.fault->sfar, 0x3000ULL);

    MemoryCheckResult cross_instruction =
        map.check(request(7, 0x1FFE, 4, AccessKind::Execute));
    SUN4V_CHECK(!cross_instruction.allowed);
    SUN4V_CHECK_EQ(cross_instruction.fault->trap,
                    TrapKind::InstructionAccessException);
    SUN4V_CHECK_EQ(cross_instruction.fault->sfar, 0x2000ULL);

    MemoryCheckResult outside =
        map.check(request(7, 0x5000, 8, AccessKind::Read));
    SUN4V_CHECK(!outside.allowed);
    SUN4V_CHECK_EQ(outside.fault->trap, TrapKind::DataAccessException);
    SUN4V_CHECK_EQ(outside.fault->reason, FaultReason::NoContainingSegment);
    SUN4V_CHECK_EQ(outside.fault->sfar, 0x5000ULL);

    MemoryCheckResult unknown_domain =
        map.check(request(99, 0x1000, 4, AccessKind::Read));
    SUN4V_CHECK(!unknown_domain.allowed);
    SUN4V_CHECK_EQ(unknown_domain.fault->reason, FaultReason::UnknownDomain);
}

void test_multi_domain_physical_overlap_configuration() {
    LDom writable_a;
    writable_a.id = 1;
    writable_a.segments.push_back(
        segment(0x0000, 0x2000, 0x10000, kReadWrite));

    LDom writable_b;
    writable_b.id = 2;
    writable_b.segments.push_back(
        segment(0x0000, 0x1000, 0x11000, kReadWrite));

    std::vector<ConfigIssue> overlap_issues =
        validate_ldom_configuration(std::vector<LDom>{writable_a, writable_b});
    SUN4V_CHECK(has_issue_code(
        overlap_issues,
        ConfigIssueCode::OverlappingWritablePhysicalMemory));

    LDomMemoryMap rejected_map(
        std::vector<LDom>{writable_a, writable_b});
    SUN4V_CHECK(!rejected_map.valid());
    SUN4V_CHECK(has_issue_code(
        rejected_map.issues(),
        ConfigIssueCode::OverlappingWritablePhysicalMemory));

    LDom shared_a;
    shared_a.id = 3;
    shared_a.segments.push_back(
        segment(0x1000, 0x1000, 0x20000, kReadOnlyExecute, true));
    LDom shared_b;
    shared_b.id = 4;
    shared_b.segments.push_back(
        segment(0x2000, 0x1000, 0x20000, kReadOnlyExecute, true));

    SUN4V_CHECK(validate_ldom_configuration(
                    std::vector<LDom>{shared_a, shared_b})
                    .empty());

    LDom unmarked_a;
    unmarked_a.id = 5;
    unmarked_a.segments.push_back(
        segment(0x0000, 0x1000, 0x30000,
                static_cast<SegmentPermissionMask>(SegmentPermission::Read),
                false));
    LDom unmarked_b;
    unmarked_b.id = 6;
    unmarked_b.segments.push_back(
        segment(0x1000, 0x1000, 0x30000,
                static_cast<SegmentPermissionMask>(SegmentPermission::Read),
                false));
    SUN4V_CHECK(has_issue_code(
        validate_ldom_configuration(
            std::vector<LDom>{unmarked_a, unmarked_b}),
        ConfigIssueCode::ReadOnlyOverlapRequiresSharedRo));

    LDom promoted_shared;
    promoted_shared.id = 7;
    promoted_shared.segments.push_back(
        segment(0x0000, 0x1000, 0x40000, kReadWrite, true));
    SUN4V_CHECK(has_issue_code(
        validate_ldom_configuration(std::vector<LDom>{promoted_shared}),
        ConfigIssueCode::SharedReadOnlyWritePromotion));
}

void test_restricted_asi_user_triggers_privileged_action() {
    AsiMatrix matrix = AsiMatrix::sun4v_default();
    const PrivilegeState user = PrivilegeState::user();
    const PrivilegeState guest = PrivilegeState::guest_supervisor();
    const PrivilegeState hypervisor = PrivilegeState::hypervisor();

    for (std::uint8_t asi :
         {ASI_MMU, ASI_QUEUE, ASI_RESTRICTED_LAST}) {
        AsiAdjudication read = matrix.adjudicate(user, asi, false);
        SUN4V_CHECK(!read.allowed());
        SUN4V_CHECK_EQ(read.trap, TrapKind::PrivilegedAction);
        SUN4V_CHECK_EQ(read.reason, FaultReason::RestrictedAsiUser);

        AsiAdjudication write = matrix.adjudicate(user, asi, true);
        SUN4V_CHECK(!write.allowed());
        SUN4V_CHECK_EQ(write.trap, TrapKind::PrivilegedAction);

        SUN4V_CHECK(matrix.adjudicate(guest, asi, true).allowed());
        SUN4V_CHECK(matrix.adjudicate(hypervisor, asi, false).allowed());
    }

    LDom domain;
    domain.id = 11;
    domain.segments.push_back(
        segment(0x0000, 0x4000, 0x100000, kAllPermissions));
    Sun4vIsolationMonitor monitor(std::vector<LDom>{domain});
    SUN4V_CHECK_EQ(monitor.trap_stack().privilege().level(),
                    PrivilegeLevel::User);

    MemoryAccessRequest asi_request =
        request(11, 0x5800, 8, AccessKind::Read, ASI_MMU);
    AccessVerdict verdict = monitor.access(asi_request);
    SUN4V_CHECK(!verdict.allowed);
    SUN4V_CHECK(verdict.fault.has_value());
    SUN4V_CHECK_EQ(verdict.fault->trap, TrapKind::PrivilegedAction);
    SUN4V_CHECK_EQ(verdict.fault->reason, FaultReason::RestrictedAsiUser);
    SUN4V_CHECK(verdict.trap_entry.has_value());
    SUN4V_CHECK(verdict.trap_entry->entered);
    SUN4V_CHECK_EQ(monitor.trap_stack().trap_level(), 1U);
    SUN4V_CHECK_EQ(monitor.trap_stack().privilege().level(),
                    PrivilegeLevel::GuestSupervisor);
    SUN4V_CHECK_EQ(monitor.trap_stack().events().back().reason,
                    FaultReason::RestrictedAsiUser);
}

void test_nofault_asi_cannot_bypass_write_protection() {
    AsiMatrix matrix = AsiMatrix::sun4v_default();
    AsiAdjudication nofault =
        matrix.adjudicate(PrivilegeState::user(),
                          ASI_PRIMARY_NOFAULT, true);
    SUN4V_CHECK(nofault.allowed());
    SUN4V_CHECK(nofault.nofault);
    SUN4V_CHECK(matrix.is_no_fault(ASI_PRIMARY_NOFAULT));
    SUN4V_CHECK(matrix.is_no_fault(ASI_SECONDARY_NOFAULT));

    LDom read_only_domain;
    read_only_domain.id = 12;
    read_only_domain.segments.push_back(
        segment(0x1000, 0x2000, 0x50000, kReadOnlyExecute));
    Sun4vIsolationMonitor monitor(std::vector<LDom>{read_only_domain});

    MemoryAccessRequest stealth_write =
        request(12, 0x1000, 8, AccessKind::Write,
                ASI_PRIMARY_NOFAULT);
    AccessVerdict verdict = monitor.access(stealth_write);
    SUN4V_CHECK(!verdict.allowed);
    SUN4V_CHECK(!verdict.mapping.has_value());
    SUN4V_CHECK(verdict.fault.has_value());
    SUN4V_CHECK_EQ(verdict.fault->trap,
                    TrapKind::DataAccessException);
    SUN4V_CHECK_EQ(verdict.fault->reason, FaultReason::PermissionDenied);
    SUN4V_CHECK_EQ(verdict.fault->sfar, 0x1000ULL);
    SUN4V_CHECK_EQ(monitor.trap_stack().trap_level(), 1U);
    SUN4V_CHECK_EQ(monitor.trap_stack().events().back().trap,
                    TrapKind::DataAccessException);

    MemoryAccessRequest secondary_nofault_write =
        request(12, 0x1100, 4, AccessKind::Write,
                ASI_SECONDARY_NOFAULT);
    AccessVerdict second = monitor.access(secondary_nofault_write);
    SUN4V_CHECK(!second.allowed);
    SUN4V_CHECK_EQ(second.fault->reason, FaultReason::PermissionDenied);
    SUN4V_CHECK_EQ(monitor.trap_stack().trap_level(), 2U);
}

void test_hypervisor_only_asi_denied_at_hpriv_zero() {
    AsiMatrix matrix = AsiMatrix::sun4v_default();
    SUN4V_CHECK(matrix.is_hypervisor_only(ASI_HYPERVISOR_CONTROL));

    AsiAdjudication guest_read = matrix.adjudicate(
        PrivilegeState::guest_supervisor(), ASI_HYPERVISOR_CONTROL, false);
    SUN4V_CHECK(!guest_read.allowed());
    SUN4V_CHECK_EQ(guest_read.decision,
                    AsiDecisionKind::HypervisorOnlyViolation);
    SUN4V_CHECK_EQ(guest_read.trap, TrapKind::PrivilegedAction);
    SUN4V_CHECK_EQ(guest_read.reason, FaultReason::HypervisorOnlyAsi);

    AsiAdjudication guest_write = matrix.adjudicate(
        PrivilegeState::guest_supervisor(), ASI_HYPERVISOR_CONTEXT, true);
    SUN4V_CHECK(!guest_write.allowed());

    SUN4V_CHECK(matrix.adjudicate(PrivilegeState::hypervisor(),
                                  ASI_HYPERVISOR_CONTROL, true)
                    .allowed());

    LDom domain;
    domain.id = 13;
    domain.segments.push_back(
        segment(0x0000, 0x1000, 0x60000, kAllPermissions));
    Sun4vIsolationMonitor monitor(std::vector<LDom>{domain});
    monitor.trap_stack().activate_guest_supervisor();

    MemoryAccessRequest hv_control =
        request(13, 0x7000, 8, AccessKind::Write,
                ASI_HYPERVISOR_CONTROL);
    AccessVerdict verdict = monitor.access(hv_control);
    SUN4V_CHECK(!verdict.allowed);
    SUN4V_CHECK_EQ(verdict.fault->reason, FaultReason::HypervisorOnlyAsi);
    SUN4V_CHECK(monitor.trap_stack().privilege().hpstate_hpriv);
    SUN4V_CHECK_EQ(monitor.trap_stack().trap_level(), 1U);
}

void test_done_blocks_saved_hpriv_escalation() {
    TrapStack cpu;
    cpu.activate_guest_supervisor();

    const std::uint64_t trap_pc = 0x100000;
    const std::uint64_t next_pc = 0x100004;
    const std::uint64_t fault_ra = 0x2000;
    TrapEntryResult entry = cpu.enter_synchronous_exception(
        TrapKind::DataAccessException, FaultReason::CrossSegmentBoundary,
        trap_pc, next_pc, fault_ra,
        TrapHandlerMode::ElevateToGuestSupervisor);
    SUN4V_CHECK(entry.entered);
    SUN4V_CHECK_EQ(cpu.trap_level(), 1U);
    SUN4V_CHECK_EQ(cpu.frames().size(), 1U);
    SUN4V_CHECK(cpu.frames().front().tstate.priv());
    SUN4V_CHECK(!cpu.frames().front().htstate.hpriv());
    SUN4V_CHECK(!cpu.frames().front().sealed_return_privilege.hpstate_hpriv);

    SUN4V_CHECK_EQ(cpu.write_top_saved_hpriv(true),
                    SavedStateWriteResult::DeniedHypervisorOnly);
    SUN4V_CHECK(!cpu.frames().front().htstate.hpriv());
    SUN4V_CHECK_EQ(cpu.write_top_saved_hpriv(false),
                    SavedStateWriteResult::DeniedHypervisorOnly);

    TrapReturnResult done = cpu.done();
    SUN4V_CHECK(done.completed);
    SUN4V_CHECK(!done.red_state);
    SUN4V_CHECK(!done.retried);
    SUN4V_CHECK_EQ(done.resume_pc, next_pc);
    SUN4V_CHECK_EQ(done.new_trap_level, 0U);
    SUN4V_CHECK_EQ(cpu.trap_level(), 0U);
    SUN4V_CHECK(cpu.frames().empty());
    SUN4V_CHECK_EQ(cpu.privilege(), PrivilegeState::guest_supervisor());
    SUN4V_CHECK(!cpu.privilege().hpstate_hpriv);
}

void test_retry_blocks_saved_hpriv_escalation() {
    TrapStack cpu;
    cpu.activate_user();

    const std::uint64_t trap_pc = 0x200000;
    const std::uint64_t next_pc = 0x200004;
    TrapEntryResult entry = cpu.enter_synchronous_exception(
        TrapKind::PrivilegedAction, FaultReason::RestrictedAsiUser,
        trap_pc, next_pc, ASI_MMU,
        TrapHandlerMode::ElevateToGuestSupervisor);
    SUN4V_CHECK(entry.entered);
    SUN4V_CHECK_EQ(cpu.privilege(), PrivilegeState::guest_supervisor());

    SUN4V_CHECK_EQ(cpu.write_top_saved_hpriv(true),
                    SavedStateWriteResult::DeniedHypervisorOnly);
    SUN4V_CHECK(!cpu.frames().front().htstate.hpriv());

    TrapReturnResult retry = cpu.retry();
    SUN4V_CHECK(retry.completed);
    SUN4V_CHECK(retry.retried);
    SUN4V_CHECK(!retry.red_state);
    SUN4V_CHECK_EQ(retry.resume_pc, trap_pc);
    SUN4V_CHECK_EQ(retry.new_trap_level, 0U);
    SUN4V_CHECK_EQ(cpu.trap_level(), 0U);
    SUN4V_CHECK_EQ(cpu.privilege(), PrivilegeState::user());
    SUN4V_CHECK(!cpu.privilege().pstate_priv);
    SUN4V_CHECK(!cpu.privilege().hpstate_hpriv);
}

void test_hypervisor_done_can_restore_guest_ring() {
    TrapStack cpu;
    cpu.activate_hypervisor();
    cpu.enter_synchronous_exception(
        TrapKind::PrivilegedAction, FaultReason::HypervisorOnlyAsi,
        0x300000, 0x300004, ASI_HYPERVISOR_CONTROL,
        TrapHandlerMode::ElevateToHypervisor);
    SUN4V_CHECK(cpu.privilege().hpstate_hpriv);

    SUN4V_CHECK_EQ(cpu.write_top_saved_hpriv(false),
                    SavedStateWriteResult::Written);
    TrapReturnResult done = cpu.done();
    SUN4V_CHECK(done.completed);
    SUN4V_CHECK_EQ(cpu.privilege(), PrivilegeState::guest_supervisor());
    SUN4V_CHECK(!cpu.privilege().hpstate_hpriv);
}

void test_nested_done_restores_previous_ring() {
    TrapStack cpu;
    cpu.activate_user();

    cpu.enter_synchronous_exception(TrapKind::DataAccessException,
                                   FaultReason::CrossSegmentBoundary,
                                   0x1, 0x2, 0x1000,
                                   TrapHandlerMode::ElevateToGuestSupervisor);
    cpu.enter_synchronous_exception(TrapKind::InstructionAccessException,
                                   FaultReason::PermissionDenied,
                                   0x10, 0x14, 0x2000,
                                   TrapHandlerMode::ElevateToGuestSupervisor);
    SUN4V_CHECK_EQ(cpu.trap_level(), 2U);
    SUN4V_CHECK_EQ(cpu.frames().size(), 2U);

    TrapReturnResult first_done = cpu.done();
    SUN4V_CHECK(first_done.completed);
    SUN4V_CHECK_EQ(first_done.resume_pc, 0x14ULL);
    SUN4V_CHECK_EQ(cpu.trap_level(), 1U);
    SUN4V_CHECK_EQ(cpu.privilege(), PrivilegeState::guest_supervisor());

    TrapReturnResult second_done = cpu.done();
    SUN4V_CHECK(second_done.completed);
    SUN4V_CHECK_EQ(second_done.resume_pc, 0x2ULL);
    SUN4V_CHECK_EQ(cpu.trap_level(), 0U);
    SUN4V_CHECK_EQ(cpu.privilege(), PrivilegeState::user());
}

void test_maxtl_synchronous_fault_enters_red_state() {
    TrapStack cpu;
    cpu.activate_user();

    for (std::uint8_t level = 0; level < MAX_TRAP_LEVEL; ++level) {
        TrapEntryResult entry = cpu.enter_synchronous_exception(
            TrapKind::DataAccessException, FaultReason::CrossSegmentBoundary,
            0x1000 + level, 0x1004 + level, 0x2000,
            TrapHandlerMode::ElevateToGuestSupervisor);
        SUN4V_CHECK(entry.entered);
        SUN4V_CHECK_EQ(cpu.trap_level(),
                        static_cast<std::uint8_t>(level + 1));
    }

    SUN4V_CHECK_EQ(cpu.trap_level(), MAXTL);
    SUN4V_CHECK_EQ(cpu.frames().size(), static_cast<std::size_t>(MAXTL));

    TrapEntryResult overflow = cpu.enter_synchronous_exception(
        TrapKind::DataAccessException, FaultReason::PermissionDenied,
        0x9000, 0x9004, 0x3000,
        TrapHandlerMode::ElevateToGuestSupervisor);
    SUN4V_CHECK(overflow.red_state);
    SUN4V_CHECK(!overflow.entered);
    SUN4V_CHECK(cpu.red_state());
    SUN4V_CHECK_EQ(cpu.trap_level(), MAXTL);
    SUN4V_CHECK_EQ(cpu.frames().size(), static_cast<std::size_t>(MAXTL));
    SUN4V_CHECK(cpu.events().back().red_state);
    SUN4V_CHECK_EQ(cpu.events().back().reason,
                    FaultReason::TrapStackOverflow);

    TrapReturnResult done = cpu.done();
    SUN4V_CHECK(done.red_state);
    SUN4V_CHECK(!done.completed);
    SUN4V_CHECK_EQ(cpu.frames().size(), static_cast<std::size_t>(MAXTL));
}

void test_monitor_maxtl_fault_chain_fuses_red_state() {
    LDom domain;
    domain.id = 21;
    domain.segments.push_back(
        segment(0x1000, 0x1000, 0x70000, kAllPermissions));
    Sun4vIsolationMonitor monitor(std::vector<LDom>{domain});
    monitor.trap_stack().activate_user();

    MemoryAccessRequest bad =
        request(21, 0x1FFC, 8, AccessKind::Write, ASI_PRIMARY);
    for (int iteration = 0; iteration < MAX_TRAP_LEVEL; ++iteration) {
        AccessVerdict verdict = monitor.access(bad);
        SUN4V_CHECK(!verdict.allowed);
        SUN4V_CHECK(!verdict.red_state);
    }
    SUN4V_CHECK_EQ(monitor.trap_stack().trap_level(), MAXTL);

    AccessVerdict final_fault = monitor.access(bad);
    SUN4V_CHECK(!final_fault.allowed);
    SUN4V_CHECK(final_fault.red_state);
    SUN4V_CHECK(monitor.trap_stack().red_state());
}

void test_dma_permissions_and_page_alignment_validation() {
    LDom dma_without_allow;
    dma_without_allow.id = 30;
    dma_without_allow.segments.push_back(
        segment(0x1000, 0x1000, 0x80000, kReadWrite));
    LDomMemoryMap dma_map(std::vector<LDom>{dma_without_allow});
    SUN4V_CHECK(dma_map.valid());

    MemoryCheckResult dma_read =
        dma_map.check(request(30, 0x1000, 4, AccessKind::DmaRead));
    SUN4V_CHECK(!dma_read.allowed);
    SUN4V_CHECK_EQ(dma_read.fault->trap, TrapKind::DataAccessException);
    SUN4V_CHECK_EQ(dma_read.fault->reason, FaultReason::PermissionDenied);

    MemoryCheckResult dma_write =
        dma_map.check(request(30, 0x1000, 8, AccessKind::DmaWrite));
    SUN4V_CHECK(!dma_write.allowed);
    SUN4V_CHECK_EQ(dma_write.fault->reason, FaultReason::PermissionDenied);

    LDom dma_allowed;
    dma_allowed.id = 31;
    dma_allowed.segments.push_back(
        segment(0x1000, 0x1000, 0x81000, kAllPermissions));
    LDomMemoryMap allowed_map(std::vector<LDom>{dma_allowed});
    SUN4V_CHECK(allowed_map.valid());
    SUN4V_CHECK(allowed_map
                    .check(request(31, 0x1000, 4, AccessKind::DmaRead))
                    .allowed);
    SUN4V_CHECK(allowed_map
                    .check(request(31, 0x1000, 8, AccessKind::DmaWrite))
                    .allowed);

    LDom misaligned_pa;
    misaligned_pa.id = 32;
    misaligned_pa.segments.push_back(
        segment(0x1000, 0x1000, 0x80800, kAllPermissions));
    SUN4V_CHECK(has_issue_code(
        validate_ldom_configuration(std::vector<LDom>{misaligned_pa}),
        ConfigIssueCode::MisalignedPhysicalBase));

    LDom misaligned_ra;
    misaligned_ra.id = 33;
    misaligned_ra.segments.push_back(
        segment(0x1001, 0x1000, 0x82000, kAllPermissions));
    SUN4V_CHECK(has_issue_code(
        validate_ldom_configuration(std::vector<LDom>{misaligned_ra}),
        ConfigIssueCode::MisalignedRealBase));

    LDom bad_alignment;
    bad_alignment.id = 34;
    bad_alignment.segments.push_back(
        segment(0x1000, 0x1000, 0x83000, kAllPermissions, false, 3));
    SUN4V_CHECK(has_issue_code(
        validate_ldom_configuration(std::vector<LDom>{bad_alignment}),
        ConfigIssueCode::InvalidPageAlignment));
}

} // namespace

int main() {
    test_ra_to_pa_translation_and_interval_boundary();
    test_multi_domain_physical_overlap_configuration();
    test_restricted_asi_user_triggers_privileged_action();
    test_nofault_asi_cannot_bypass_write_protection();
    test_hypervisor_only_asi_denied_at_hpriv_zero();
    test_done_blocks_saved_hpriv_escalation();
    test_retry_blocks_saved_hpriv_escalation();
    test_hypervisor_done_can_restore_guest_ring();
    test_nested_done_restores_previous_ring();
    test_maxtl_synchronous_fault_enters_red_state();
    test_monitor_maxtl_fault_chain_fuses_red_state();
    test_dma_permissions_and_page_alignment_validation();

    if (g_failures == 0) {
        std::cout << "All sun4v LDom isolation tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " sun4v isolation check(s) failed\n";
    return 1;
}
