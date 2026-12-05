#include "sun4v/ldom_isolation.hpp"

#include <algorithm>
#include <limits>
#include <string>
#include <utility>

namespace sun4v::isolation {

namespace {

std::uint64_t checked_end(std::uint64_t base, std::uint64_t length) {
    return base + length;
}

bool is_power_of_two(std::uint64_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

bool intervals_overlap(std::uint64_t left_start, std::uint64_t left_end,
                       std::uint64_t right_start,
                       std::uint64_t right_end) noexcept {
    return left_start < right_end && right_start < left_end;
}

ConfigIssue make_issue(ConfigIssueCode code, std::string message) {
    return ConfigIssue{code, std::move(message)};
}

} // namespace

std::vector<ConfigIssue>
validate_ldom_configuration(const std::vector<LDom>& domains) {
    std::vector<ConfigIssue> issues;

    for (std::size_t domain_index = 0; domain_index < domains.size();
         ++domain_index) {
        const LDom& domain = domains[domain_index];

        for (std::size_t other_index = domain_index + 1;
             other_index < domains.size(); ++other_index) {
            if (domain.id == domains[other_index].id) {
                ConfigIssue issue = make_issue(
                    ConfigIssueCode::DuplicateDomainId,
                    "Logical domain id " + std::to_string(domain.id) +
                        " is duplicated");
                issue.domain_a = domain.id;
                issue.domain_b = domains[other_index].id;
                issues.push_back(std::move(issue));
            }
        }

        if (domain.segments.empty()) {
            ConfigIssue issue = make_issue(
                ConfigIssueCode::EmptySegmentTable,
                "LDom " + std::to_string(domain.id) +
                    " has no RA-to-PA segments");
            issue.domain_a = domain.id;
            issues.push_back(std::move(issue));
        }

        for (std::size_t segment_index = 0;
             segment_index < domain.segments.size(); ++segment_index) {
            const LDomSegment& segment = domain.segments[segment_index];
            const auto add_segment_issue = [&](ConfigIssueCode code,
                                               std::string message) {
                ConfigIssue issue = make_issue(code, std::move(message));
                issue.domain_a = domain.id;
                issue.segment_a = segment_index;
                issues.push_back(std::move(issue));
            };

            if (segment.length == 0) {
                add_segment_issue(
                    ConfigIssueCode::InvalidSegmentLength,
                    "LDom " + std::to_string(domain.id) + " segment " +
                        std::to_string(segment_index) + " has zero length");
            }

            if (!is_power_of_two(segment.page_alignment)) {
                add_segment_issue(
                    ConfigIssueCode::InvalidPageAlignment,
                    "LDom " + std::to_string(domain.id) + " segment " +
                        std::to_string(segment_index) +
                        " page alignment must be a non-zero power of two");
            } else {
                if (segment.ra_base % segment.page_alignment != 0) {
                    add_segment_issue(
                        ConfigIssueCode::MisalignedRealBase,
                        "LDom " + std::to_string(domain.id) + " segment " +
                            std::to_string(segment_index) +
                            " RA base is not page aligned");
                }
                if (segment.pa_base % segment.page_alignment != 0) {
                    add_segment_issue(
                        ConfigIssueCode::MisalignedPhysicalBase,
                        "LDom " + std::to_string(domain.id) + " segment " +
                            std::to_string(segment_index) +
                            " PA base is not page aligned");
                }
                if (segment.length % segment.page_alignment != 0) {
                    add_segment_issue(
                        ConfigIssueCode::MisalignedSegmentLength,
                        "LDom " + std::to_string(domain.id) + " segment " +
                            std::to_string(segment_index) +
                            " length is not a multiple of page alignment");
                }
            }

            if (segment.length > std::numeric_limits<std::uint64_t>::max() -
                                      segment.ra_base) {
                add_segment_issue(
                    ConfigIssueCode::AddressRangeOverflow,
                    "LDom " + std::to_string(domain.id) + " segment " +
                        std::to_string(segment_index) +
                        " RA range overflows uint64");
            }
            if (segment.length > std::numeric_limits<std::uint64_t>::max() -
                                      segment.pa_base) {
                add_segment_issue(
                    ConfigIssueCode::AddressRangeOverflow,
                    "LDom " + std::to_string(domain.id) + " segment " +
                        std::to_string(segment_index) +
                        " PA range overflows uint64");
            }

            constexpr SegmentPermissionMask known_permissions =
                static_cast<SegmentPermissionMask>(SegmentPermission::Read) |
                static_cast<SegmentPermissionMask>(SegmentPermission::Write) |
                static_cast<SegmentPermissionMask>(SegmentPermission::Execute) |
                static_cast<SegmentPermissionMask>(
                    SegmentPermission::DmaAllow);
            if ((segment.permissions &
                 static_cast<SegmentPermissionMask>(~known_permissions)) != 0) {
                add_segment_issue(
                    ConfigIssueCode::UnknownPermissionBit,
                    "LDom " + std::to_string(domain.id) + " segment " +
                        std::to_string(segment_index) +
                        " has an unknown permission bit");
            }

            if (segment.shared_read_only) {
                if (!has_permission(segment.permissions,
                                    SegmentPermission::Read)) {
                    add_segment_issue(
                        ConfigIssueCode::SharedReadOnlyRequiresRead,
                        "LDom " + std::to_string(domain.id) + " segment " +
                            std::to_string(segment_index) +
                            " marked SHARED_RO must grant READ");
                }
                if (has_permission(segment.permissions,
                                   SegmentPermission::Write)) {
                    add_segment_issue(
                        ConfigIssueCode::SharedReadOnlyWritePromotion,
                        "LDom " + std::to_string(domain.id) + " segment " +
                            std::to_string(segment_index) +
                            " SHARED_RO segment must not grant WRITE");
                }
            }
        }

        for (std::size_t left = 0; left < domain.segments.size(); ++left) {
            for (std::size_t right = left + 1;
                 right < domain.segments.size(); ++right) {
                const LDomSegment& first = domain.segments[left];
                const LDomSegment& second = domain.segments[right];
                if (first.length == 0 || second.length == 0 ||
                    first.ra_base > std::numeric_limits<std::uint64_t>::max() -
                                        first.length ||
                    second.ra_base >
                        std::numeric_limits<std::uint64_t>::max() -
                            second.length) {
                    continue;
                }

                const std::uint64_t first_end = checked_end(first.ra_base,
                                                            first.length);
                const std::uint64_t second_end = checked_end(second.ra_base,
                                                             second.length);
                if (intervals_overlap(first.ra_base, first_end,
                                      second.ra_base, second_end)) {
                    ConfigIssue issue = make_issue(
                        ConfigIssueCode::OverlappingRealAddressSegments,
                        "LDom " + std::to_string(domain.id) +
                            " RA segments " + std::to_string(left) +
                            " and " + std::to_string(right) + " overlap");
                    issue.domain_a = domain.id;
                    issue.segment_a = left;
                    issue.segment_b = right;
                    issues.push_back(std::move(issue));
                }
            }
        }
    }

    for (std::size_t left_domain = 0; left_domain < domains.size();
         ++left_domain) {
        for (std::size_t right_domain = left_domain + 1;
             right_domain < domains.size(); ++right_domain) {
            const LDom& first_domain = domains[left_domain];
            const LDom& second_domain = domains[right_domain];

            for (std::size_t first_index = 0;
                 first_index < first_domain.segments.size(); ++first_index) {
                for (std::size_t second_index = 0;
                     second_index < second_domain.segments.size();
                     ++second_index) {
                    const LDomSegment& first =
                        first_domain.segments[first_index];
                    const LDomSegment& second =
                        second_domain.segments[second_index];

                    if (first.length == 0 || second.length == 0 ||
                        first.pa_base >
                            std::numeric_limits<std::uint64_t>::max() -
                                first.length ||
                        second.pa_base >
                            std::numeric_limits<std::uint64_t>::max() -
                                second.length) {
                        continue;
                    }

                    const std::uint64_t first_end =
                        checked_end(first.pa_base, first.length);
                    const std::uint64_t second_end =
                        checked_end(second.pa_base, second.length);
                    if (!intervals_overlap(first.pa_base, first_end,
                                           second.pa_base, second_end)) {
                        continue;
                    }

                    const std::uint64_t overlap_start =
                        std::max(first.pa_base, second.pa_base);
                    const std::uint64_t overlap_end =
                        std::min(first_end, second_end);

                    const bool first_writable = has_permission(
                        first.permissions, SegmentPermission::Write);
                    const bool second_writable = has_permission(
                        second.permissions, SegmentPermission::Write);

                    if (first_writable || second_writable) {
                        ConfigIssue issue = make_issue(
                            ConfigIssueCode::OverlappingWritablePhysicalMemory,
                            "LDom " + std::to_string(first_domain.id) +
                                " and LDom " +
                                std::to_string(second_domain.id) +
                                " share an intersecting writable PA range " +
                                "[" + std::to_string(overlap_start) + ", " +
                                std::to_string(overlap_end) + ")");
                        issue.domain_a = first_domain.id;
                        issue.domain_b = second_domain.id;
                        issue.segment_a = first_index;
                        issue.segment_b = second_index;
                        issue.physical_start = overlap_start;
                        issue.physical_end_exclusive = overlap_end;
                        issues.push_back(std::move(issue));
                        continue;
                    }

                    if (!first.shared_read_only || !second.shared_read_only) {
                        ConfigIssue issue = make_issue(
                            ConfigIssueCode::ReadOnlyOverlapRequiresSharedRo,
                            "Cross-domain read-only PA overlap [" +
                                std::to_string(overlap_start) + ", " +
                                std::to_string(overlap_end) +
                                ") requires SHARED_RO on both segments");
                        issue.domain_a = first_domain.id;
                        issue.domain_b = second_domain.id;
                        issue.segment_a = first_index;
                        issue.segment_b = second_index;
                        issue.physical_start = overlap_start;
                        issue.physical_end_exclusive = overlap_end;
                        issues.push_back(std::move(issue));
                    }
                }
            }
        }
    }

    return issues;
}

LDomMemoryMap::LDomMemoryMap(std::vector<LDom> domains)
    : domains_(std::move(domains)),
      issues_(validate_ldom_configuration(domains_)) {}

bool LDomMemoryMap::valid() const noexcept {
    return issues_.empty();
}

const std::vector<ConfigIssue>& LDomMemoryMap::issues() const noexcept {
    return issues_;
}

const std::vector<LDom>& LDomMemoryMap::domains() const noexcept {
    return domains_;
}

const LDom* LDomMemoryMap::find_domain(std::uint32_t domain_id) const noexcept {
    for (const LDom& domain : domains_) {
        if (domain.id == domain_id) {
            return &domain;
        }
    }
    return nullptr;
}

MemoryCheckResult LDomMemoryMap::check(
    const MemoryAccessRequest& request) const {
    MemoryCheckResult result;

    auto make_fault = [&](TrapKind trap, FaultReason reason,
                          std::uint64_t precise_ra) {
        FaultInfo fault;
        fault.trap = trap;
        fault.reason = reason;
        fault.sfar = precise_ra;
        fault.requested_ra = request.ra;
        fault.first_invalid_ra = precise_ra;
        fault.access_size = request.size;
        fault.asi = request.asi;
        fault.domain_id = request.domain_id;
        fault.message = fault_reason_name(reason);
        result.fault = std::move(fault);
        return result;
    };

    const TrapKind access_trap = is_instruction_fetch(request.kind)
                                      ? TrapKind::InstructionAccessException
                                      : TrapKind::DataAccessException;

    if (!valid()) {
        return make_fault(access_trap, FaultReason::InvalidConfiguration,
                          request.ra);
    }

    if (request.size == 0) {
        return make_fault(access_trap, FaultReason::ZeroLengthAccess,
                          request.ra);
    }

    if (request.ra > std::numeric_limits<std::uint64_t>::max() -
                          request.size) {
        return make_fault(access_trap, FaultReason::AddressRangeOverflow,
                          request.ra);
    }

    const std::uint64_t request_end = request.ra + request.size;
    const LDom* domain = find_domain(request.domain_id);
    if (domain == nullptr) {
        return make_fault(access_trap, FaultReason::UnknownDomain, request.ra);
    }

    const LDomSegment* containing = nullptr;
    std::size_t containing_index = 0;
    for (std::size_t index = 0; index < domain->segments.size(); ++index) {
        const LDomSegment& segment = domain->segments[index];
        if (segment.length == 0) {
            continue;
        }
        const std::uint64_t segment_end =
            checked_end(segment.ra_base, segment.length);
        if (request.ra >= segment.ra_base && request.ra < segment_end) {
            containing = &segment;
            containing_index = index;
            break;
        }
    }

    if (containing == nullptr) {
        return make_fault(access_trap, FaultReason::NoContainingSegment,
                          request.ra);
    }

    const std::uint64_t segment_end =
        checked_end(containing->ra_base, containing->length);
    if (request_end > segment_end) {
        return make_fault(access_trap, FaultReason::CrossSegmentBoundary,
                          segment_end);
    }

    const SegmentPermissionMask required = required_permissions(request.kind);
    if (!has_all_permissions(containing->permissions, required)) {
        return make_fault(access_trap, FaultReason::PermissionDenied,
                          request.ra);
    }

    RaToPaMapping mapping;
    mapping.domain_id = domain->id;
    mapping.segment_index = containing_index;
    mapping.ra = request.ra;
    mapping.size = request.size;
    mapping.ra_base = containing->ra_base;
    mapping.ra_end_exclusive = segment_end;
    mapping.pa = containing->pa_base + (request.ra - containing->ra_base);
    mapping.pa_end_exclusive = mapping.pa + request.size;

    result.allowed = true;
    result.mapping = std::move(mapping);
    return result;
}

AsiMatrix::AsiMatrix() : AsiMatrix(sun4v_default()) {}

AsiMatrix::AsiMatrix(std::vector<std::uint8_t> hypervisor_only_asis)
    : hypervisor_only_asis_(std::move(hypervisor_only_asis)) {}

AsiMatrix AsiMatrix::sun4v_default() {
    return AsiMatrix{std::vector<std::uint8_t>{ASI_HYPERVISOR_CONTROL,
                                               ASI_HYPERVISOR_CONTEXT}};
}

bool AsiMatrix::is_restricted(std::uint8_t asi) const noexcept {
    return asi <= ASI_RESTRICTED_LAST;
}

bool AsiMatrix::is_hypervisor_only(std::uint8_t asi) const noexcept {
    return std::find(hypervisor_only_asis_.begin(),
                     hypervisor_only_asis_.end(), asi) !=
           hypervisor_only_asis_.end();
}

bool AsiMatrix::is_no_fault(std::uint8_t asi) const noexcept {
    return asi == ASI_PRIMARY_NOFAULT || asi == ASI_SECONDARY_NOFAULT;
}

AsiAdjudication AsiMatrix::adjudicate(const PrivilegeState& privilege,
                                      std::uint8_t asi,
                                      bool write) const {
    AsiAdjudication result;
    result.asi = asi;
    result.nofault = is_no_fault(asi);
    const std::string access_name = write ? "write" : "read";

    if (is_hypervisor_only(asi) && !privilege.hpstate_hpriv) {
        result.decision = AsiDecisionKind::HypervisorOnlyViolation;
        result.trap = TrapKind::PrivilegedAction;
        result.reason = FaultReason::HypervisorOnlyAsi;
        result.message = "ASI 0x" +
                        std::to_string(static_cast<unsigned>(asi)) +
                        " is hypervisor-only; " + access_name +
                        " from HPRIV=0 is denied";
        return result;
    }

    if (is_restricted(asi) && !privilege.restricted_asi_allowed()) {
        result.decision = AsiDecisionKind::RestrictedPrivilegeViolation;
        result.trap = TrapKind::PrivilegedAction;
        result.reason = FaultReason::RestrictedAsiUser;
        result.message = "Restricted ASI 0x" +
                          std::to_string(static_cast<unsigned>(asi)) +
                          " requires PSTATE.PRIV=1 or HPSTATE.HPRIV=1";
        return result;
    }

    result.decision = AsiDecisionKind::Allowed;
    result.message = "ASI 0x" +
                     std::to_string(static_cast<unsigned>(asi)) + " " +
                     access_name + " is permitted by the ASI matrix";
    return result;
}

TrapStack::TrapStack(std::uint8_t max_trap_level)
    : max_trap_level_(max_trap_level == 0 ? MAX_TRAP_LEVEL : max_trap_level) {}

void TrapStack::reset() noexcept {
    trap_level_ = 0;
    red_state_ = false;
    privilege_ = PrivilegeState::user();
    sfar_ = 0;
    event_sequence_ = 0;
    frames_.clear();
    events_.clear();
}

void TrapStack::set_privilege(PrivilegeState state) noexcept {
    if (!red_state_) {
        privilege_ = state;
    }
}

void TrapStack::record_event(TrapKind trap, FaultReason reason,
                             std::uint8_t before, std::uint8_t after,
                             std::uint64_t fault_sfar, bool entered_stack,
                             bool red_state) {
    TrapEvent event;
    event.sequence = ++event_sequence_;
    event.trap = trap;
    event.reason = reason;
    event.level_before = before;
    event.level_after = after;
    event.sfar = fault_sfar;
    event.entered_stack = entered_stack;
    event.red_state = red_state;
    events_.push_back(std::move(event));
}

void TrapStack::enter_red_state(FaultReason reason,
                                std::uint64_t fault_sfar, TrapKind trap) {
    red_state_ = true;
    sfar_ = fault_sfar;
    record_event(trap, reason, trap_level_, trap_level_, fault_sfar, false,
                 true);
}

TrapEntryResult TrapStack::enter_synchronous_exception(
    TrapKind trap, FaultReason reason, std::uint64_t trap_pc,
    std::uint64_t next_pc, std::uint64_t fault_sfar,
    TrapHandlerMode mode) {
    TrapEntryResult result;
    result.level_before = trap_level_;

    if (red_state_) {
        result.red_state = true;
        result.message = "Processor is already in RED_STATE";
        return result;
    }

    if (trap_level_ >= max_trap_level_) {
        result.red_state = true;
        result.level_after = trap_level_;
        result.message = "Synchronous protection at TL=MAXTL enters RED_STATE";
        enter_red_state(FaultReason::TrapStackOverflow, fault_sfar, trap);
        return result;
    }

    TrapFrame frame;
    frame.tstate = PstateImage::from_privilege(privilege_);
    frame.htstate = HpstateImage::from_privilege(privilege_);
    frame.sealed_return_privilege = privilege_;
    frame.trap = trap;
    frame.reason = reason;
    frame.tpc = trap_pc;
    frame.tnpc = next_pc;
    frame.sfar = fault_sfar;
    frame.level_before = trap_level_;
    frame.level_after = static_cast<std::uint8_t>(trap_level_ + 1);

    frames_.push_back(std::move(frame));
    trap_level_ = frame.level_after;

    if (mode == TrapHandlerMode::ElevateToHypervisor) {
        privilege_ = PrivilegeState::hypervisor();
    } else {
        privilege_ = PrivilegeState::guest_supervisor();
    }

    sfar_ = fault_sfar;
    result.entered = true;
    result.level_after = trap_level_;
    result.frame_index = frames_.size() - 1;
    result.message = "Trap frame pushed; privilege elevated";
    record_event(trap, reason, result.level_before, result.level_after,
                 fault_sfar, true, false);
    return result;
}

SavedStateWriteResult TrapStack::write_top_saved_hpriv(bool hpriv) {
    if (red_state_) {
        return SavedStateWriteResult::RedState;
    }
    if (frames_.empty()) {
        return SavedStateWriteResult::NoTrapFrame;
    }

    if (privilege_.hpstate_hpriv) {
        frames_.back().htstate.set_hpriv(hpriv);
        return SavedStateWriteResult::Written;
    }

    record_event(TrapKind::PrivilegedAction,
                 FaultReason::HypervisorStateWriteDenied, trap_level_,
                 trap_level_, frames_.back().sfar, false, false);
    return SavedStateWriteResult::DeniedHypervisorOnly;
}

TrapReturnResult TrapStack::complete_return(bool retry_instruction) {
    TrapReturnResult result;
    result.retried = retry_instruction;

    if (red_state_) {
        result.red_state = true;
        result.message = "DONE/RETRY blocked in RED_STATE";
        return result;
    }
    if (frames_.empty()) {
        result.message = "DONE/RETRY without a trap frame";
        return result;
    }

    const TrapFrame& frame = frames_.back();
    const PrivilegeState restored = frame.return_privilege();
    const std::uint64_t resume_pc =
        retry_instruction ? frame.tpc : frame.tnpc;
    const std::uint64_t fault_sfar = frame.sfar;

    if (!privilege_.hpstate_hpriv && restored.hpstate_hpriv) {
        FaultInfo security_fault;
        security_fault.trap = TrapKind::RedState;
        security_fault.reason =
            FaultReason::IllegalReturnPrivilegeEscalation;
        security_fault.sfar = fault_sfar;
        security_fault.first_invalid_ra = fault_sfar;
        security_fault.message =
            "DONE/RETRY refused HPRIV escalation from HPRIV=0";
        result.security_fault = security_fault;
        result.red_state = true;
        result.message = security_fault.message;
        enter_red_state(FaultReason::IllegalReturnPrivilegeEscalation,
                         fault_sfar, TrapKind::RedState);
        return result;
    }

    result.completed = true;
    result.resume_pc = resume_pc;
    result.new_trap_level = static_cast<std::uint8_t>(trap_level_ - 1);
    result.restored_privilege = restored;

    privilege_ = restored;
    trap_level_ = result.new_trap_level;
    frames_.pop_back();
    record_event(TrapKind::None, FaultReason::None,
                  static_cast<std::uint8_t>(result.new_trap_level + 1),
                  result.new_trap_level, fault_sfar, false, false);
    return result;
}

TrapReturnResult TrapStack::done() {
    return complete_return(false);
}

TrapReturnResult TrapStack::retry() {
    return complete_return(true);
}

Sun4vIsolationMonitor::Sun4vIsolationMonitor(
    std::vector<LDom> domains, AsiMatrix asi_matrix,
    std::uint8_t max_trap_level)
    : memory_map_(std::move(domains)),
      asi_matrix_(std::move(asi_matrix)),
      trap_stack_(max_trap_level) {}

TrapEntryResult Sun4vIsolationMonitor::raise_fault(
    const MemoryAccessRequest& request, FaultInfo fault,
    TrapHandlerMode mode) {
    trap_stack_.set_sfar(fault.sfar);
    return trap_stack_.enter_synchronous_exception(
        fault.trap, fault.reason, request.instruction_pc,
        request.next_instruction_pc, fault.sfar, mode);
}

AccessVerdict Sun4vIsolationMonitor::access(
    const MemoryAccessRequest& request) {
    AccessVerdict verdict;

    if (trap_stack_.red_state()) {
        verdict.red_state = true;
        FaultInfo fault;
        fault.trap = TrapKind::RedState;
        fault.reason = FaultReason::RedStateEntered;
        fault.sfar = trap_stack_.sfar();
        fault.requested_ra = request.ra;
        fault.first_invalid_ra = trap_stack_.sfar();
        fault.access_size = request.size;
        fault.asi = request.asi;
        fault.domain_id = request.domain_id;
        fault.message = fault_reason_name(FaultReason::RedStateEntered);
        verdict.fault = std::move(fault);
        return verdict;
    }

    const bool write_like = request.kind == AccessKind::Write ||
                            request.kind == AccessKind::DmaWrite;
    AsiAdjudication asi = asi_matrix_.adjudicate(
        trap_stack_.privilege(), request.asi, write_like);
    verdict.asi = asi;

    if (!asi.allowed()) {
        FaultInfo fault;
        fault.trap = asi.trap;
        fault.reason = asi.reason;
        fault.sfar = request.ra;
        fault.requested_ra = request.ra;
        fault.first_invalid_ra = request.ra;
        fault.access_size = request.size;
        fault.asi = request.asi;
        fault.domain_id = request.domain_id;
        fault.message = asi.message;
        verdict.fault = fault;

        const TrapHandlerMode mode =
            asi.reason == FaultReason::HypervisorOnlyAsi
                ? TrapHandlerMode::ElevateToHypervisor
                : TrapHandlerMode::ElevateToGuestSupervisor;
        verdict.trap_entry = raise_fault(request, std::move(fault), mode);
        verdict.red_state = trap_stack_.red_state();
        return verdict;
    }

    MemoryCheckResult memory = memory_map_.check(request);
    if (memory.allowed && memory.mapping.has_value()) {
        verdict.allowed = true;
        verdict.mapping = std::move(memory.mapping);
        return verdict;
    }

    FaultInfo fault = memory.fault.value_or(FaultInfo{});
    if (fault.trap == TrapKind::None) {
        fault.trap = is_instruction_fetch(request.kind)
                         ? TrapKind::InstructionAccessException
                         : TrapKind::DataAccessException;
        fault.reason = FaultReason::NoContainingSegment;
    }
    verdict.fault = fault;

    verdict.trap_entry = raise_fault(
        request, std::move(fault),
        TrapHandlerMode::ElevateToGuestSupervisor);
    verdict.red_state = trap_stack_.red_state();
    return verdict;
}

std::string trap_kind_name(TrapKind kind) {
    switch (kind) {
    case TrapKind::None:
        return "NONE";
    case TrapKind::DataAccessException:
        return "DATA_ACCESS_EXCEPTION";
    case TrapKind::InstructionAccessException:
        return "INSTRUCTION_ACCESS_EXCEPTION";
    case TrapKind::PrivilegedAction:
        return "PRIVILEGED_ACTION";
    case TrapKind::RedState:
        return "RED_STATE";
    }
    return "UNKNOWN_TRAP";
}

std::string fault_reason_name(FaultReason reason) {
    switch (reason) {
    case FaultReason::None:
        return "NONE";
    case FaultReason::UnknownDomain:
        return "UNKNOWN_DOMAIN";
    case FaultReason::ZeroLengthAccess:
        return "ZERO_LENGTH_ACCESS";
    case FaultReason::AddressRangeOverflow:
        return "ADDRESS_RANGE_OVERFLOW";
    case FaultReason::NoContainingSegment:
        return "NO_CONTAINING_SEGMENT";
    case FaultReason::CrossSegmentBoundary:
        return "CROSS_SEGMENT_BOUNDARY";
    case FaultReason::PermissionDenied:
        return "PERMISSION_DENIED";
    case FaultReason::InvalidConfiguration:
        return "INVALID_CONFIGURATION";
    case FaultReason::RestrictedAsiUser:
        return "RESTRICTED_ASI_USER";
    case FaultReason::HypervisorOnlyAsi:
        return "HYPERVISOR_ONLY_ASI";
    case FaultReason::HypervisorStateWriteDenied:
        return "HYPERVISOR_STATE_WRITE_DENIED";
    case FaultReason::IllegalReturnPrivilegeEscalation:
        return "ILLEGAL_RETURN_PRIVILEGE_ESCALATION";
    case FaultReason::TrapStackOverflow:
        return "TRAP_STACK_OVERFLOW";
    case FaultReason::RedStateEntered:
        return "RED_STATE_ENTERED";
    }
    return "UNKNOWN_FAULT";
}

} // namespace sun4v::isolation
