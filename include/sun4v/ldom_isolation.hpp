#ifndef SUN4V_LDOM_ISOLATION_HPP
#define SUN4V_LDOM_ISOLATION_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sun4v::isolation {

// UltraSPARC Architecture 2007 / sun4v audit model constants.
inline constexpr std::uint8_t MAX_TRAP_LEVEL = 3;
inline constexpr std::uint8_t MAXTL = MAX_TRAP_LEVEL;

inline constexpr std::uint8_t ASI_RESTRICTED_FIRST = 0x00;
inline constexpr std::uint8_t ASI_RESTRICTED_LAST = 0x7F;
inline constexpr std::uint8_t ASI_UNRESTRICTED_FIRST = 0x80;
inline constexpr std::uint8_t ASI_UNRESTRICTED_LAST = 0xFF;

// Values explicitly called out by the task/sun4v queue and MMU spaces.
inline constexpr std::uint8_t ASI_MMU = 0x58;
inline constexpr std::uint8_t ASI_QUEUE = 0x25;
inline constexpr std::uint8_t ASI_PRIMARY = 0x80;
inline constexpr std::uint8_t ASI_SECONDARY = 0x81;
inline constexpr std::uint8_t ASI_PRIMARY_NOFAULT = 0x82;
inline constexpr std::uint8_t ASI_SECONDARY_NOFAULT = 0x83;

// Implementation-defined hypervisor control window used by this simulation
// host.  The policy is extensible through AsiMatrix construction.
inline constexpr std::uint8_t ASI_HYPERVISOR_CONTROL = 0x70;
inline constexpr std::uint8_t ASI_HYPERVISOR_CONTEXT = 0x71;

// PSTATE.PRIV is architecturally bit 2 in the SPARCv9 PSTATE image.
inline constexpr std::uint64_t PSTATE_PRIV_BIT = std::uint64_t{1} << 2;
// HPSTATE.HPRIV is bit 0 in the UltraSPARC 2007 hyperprivileged state.
inline constexpr std::uint64_t HPSTATE_HPRIV_BIT = std::uint64_t{1} << 0;

enum class PrivilegeLevel : std::uint8_t {
    User = 0,
    GuestSupervisor = 1,
    Hypervisor = 2,
};

struct PrivilegeState {
    bool pstate_priv = false;
    bool hpstate_hpriv = false;

    constexpr PrivilegeState() noexcept = default;
    constexpr PrivilegeState(bool pstatePriv, bool hpstateHpriv) noexcept
        : pstate_priv(pstatePriv), hpstate_hpriv(hpstateHpriv) {}

    static constexpr PrivilegeState user() noexcept {
        return PrivilegeState{false, false};
    }

    static constexpr PrivilegeState guest_supervisor() noexcept {
        return PrivilegeState{true, false};
    }

    // HPRIV is the authoritative hypervisor ring bit.  Trap entry also keeps
    // PSTATE.PRIV set while executing hypervisor handler code.
    static constexpr PrivilegeState hypervisor() noexcept {
        return PrivilegeState{true, true};
    }

    constexpr PrivilegeLevel level() const noexcept {
        if (hpstate_hpriv) {
            return PrivilegeLevel::Hypervisor;
        }
        return pstate_priv ? PrivilegeLevel::GuestSupervisor
                           : PrivilegeLevel::User;
    }

    constexpr bool restricted_asi_allowed() const noexcept {
        return pstate_priv || hpstate_hpriv;
    }

    constexpr bool operator==(const PrivilegeState& other) const noexcept {
        return pstate_priv == other.pstate_priv &&
               hpstate_hpriv == other.hpstate_hpriv;
    }
};

enum class SegmentPermission : std::uint8_t {
    Read = std::uint8_t{1} << 0,
    Write = std::uint8_t{1} << 1,
    Execute = std::uint8_t{1} << 2,
    DmaAllow = std::uint8_t{1} << 3,
};

using SegmentPermissionMask = std::uint8_t;

constexpr SegmentPermissionMask operator|(SegmentPermission left,
                                         SegmentPermission right) noexcept {
    return static_cast<SegmentPermissionMask>(
        static_cast<std::uint8_t>(left) | static_cast<std::uint8_t>(right));
}

constexpr SegmentPermissionMask operator|(SegmentPermissionMask left,
                                          SegmentPermission right) noexcept {
    return static_cast<SegmentPermissionMask>(
        left | static_cast<std::uint8_t>(right));
}

constexpr bool has_permission(SegmentPermissionMask mask,
                              SegmentPermission permission) noexcept {
    return (mask & static_cast<std::uint8_t>(permission)) != 0;
}

constexpr bool has_all_permissions(SegmentPermissionMask mask,
                                   SegmentPermissionMask required) noexcept {
    return (mask & required) == required;
}

enum class AccessKind : std::uint8_t {
    Read,
    Write,
    Execute,
    DmaRead,
    DmaWrite,
};

constexpr SegmentPermissionMask required_permissions(AccessKind kind) noexcept {
    switch (kind) {
    case AccessKind::Read:
        return static_cast<SegmentPermissionMask>(SegmentPermission::Read);
    case AccessKind::Write:
        return static_cast<SegmentPermissionMask>(SegmentPermission::Write);
    case AccessKind::Execute:
        return static_cast<SegmentPermissionMask>(SegmentPermission::Execute);
    case AccessKind::DmaRead:
        return SegmentPermission::Read | SegmentPermission::DmaAllow;
    case AccessKind::DmaWrite:
        return SegmentPermission::Write | SegmentPermission::DmaAllow;
    }
    return 0;
}

constexpr bool is_instruction_fetch(AccessKind kind) noexcept {
    return kind == AccessKind::Execute;
}

struct LDomSegment {
    std::uint64_t ra_base = 0;
    std::uint64_t length = 0;
    std::uint64_t pa_base = 0;
    std::uint64_t page_alignment = 4096;
    SegmentPermissionMask permissions =
        SegmentPermission::Read | SegmentPermission::Write |
        SegmentPermission::Execute | SegmentPermission::DmaAllow;

    // Explicit marker for cross-domain read-only shared physical pages.
    // A marked segment must not carry WRITE permission.
    bool shared_read_only = false;
    std::string name;
};

struct LDom {
    std::uint32_t id = 0;
    std::string name;
    std::vector<LDomSegment> segments;
};

enum class ConfigIssueCode : std::uint8_t {
    Ok = 0,
    DuplicateDomainId,
    EmptySegmentTable,
    InvalidSegmentLength,
    InvalidPageAlignment,
    MisalignedRealBase,
    MisalignedPhysicalBase,
    MisalignedSegmentLength,
    AddressRangeOverflow,
    UnknownPermissionBit,
    SharedReadOnlyRequiresRead,
    SharedReadOnlyWritePromotion,
    OverlappingRealAddressSegments,
    OverlappingWritablePhysicalMemory,
    ReadOnlyOverlapRequiresSharedRo,
};

struct ConfigIssue {
    ConfigIssueCode code = ConfigIssueCode::Ok;
    std::string message;
    std::uint32_t domain_a = 0;
    std::uint32_t domain_b = 0;
    std::size_t segment_a = static_cast<std::size_t>(-1);
    std::size_t segment_b = static_cast<std::size_t>(-1);
    std::uint64_t physical_start = 0;
    std::uint64_t physical_end_exclusive = 0;
};

std::vector<ConfigIssue>
validate_ldom_configuration(const std::vector<LDom>& domains);

enum class TrapKind : std::uint8_t {
    None = 0,
    DataAccessException,
    InstructionAccessException,
    PrivilegedAction,
    RedState,
};

enum class FaultReason : std::uint8_t {
    None = 0,
    UnknownDomain,
    ZeroLengthAccess,
    AddressRangeOverflow,
    NoContainingSegment,
    CrossSegmentBoundary,
    PermissionDenied,
    InvalidConfiguration,
    RestrictedAsiUser,
    HypervisorOnlyAsi,
    HypervisorStateWriteDenied,
    IllegalReturnPrivilegeEscalation,
    TrapStackOverflow,
    RedStateEntered,
};

struct FaultInfo {
    TrapKind trap = TrapKind::None;
    FaultReason reason = FaultReason::None;

    // Synchronization Fault Address Register value.  For an interval check
    // this is the first precise real address rejected by the boundary.
    std::uint64_t sfar = 0;
    std::uint64_t requested_ra = 0;
    std::uint64_t first_invalid_ra = 0;
    std::uint64_t access_size = 0;
    std::uint8_t asi = 0;
    std::uint32_t domain_id = 0;
    std::string message;
};

struct MemoryAccessRequest {
    std::uint32_t domain_id = 0;
    std::uint64_t ra = 0;
    std::uint64_t size = 1;
    AccessKind kind = AccessKind::Read;
    std::uint8_t asi = ASI_PRIMARY;
    std::uint64_t instruction_pc = 0;
    std::uint64_t next_instruction_pc = 0;
};

struct RaToPaMapping {
    std::uint32_t domain_id = 0;
    std::size_t segment_index = 0;
    std::uint64_t ra = 0;
    std::uint64_t size = 0;
    std::uint64_t ra_base = 0;
    std::uint64_t ra_end_exclusive = 0;
    std::uint64_t pa = 0;
    std::uint64_t pa_end_exclusive = 0;
};

struct MemoryCheckResult {
    bool allowed = false;
    std::optional<RaToPaMapping> mapping;
    std::optional<FaultInfo> fault;
};

class LDomMemoryMap {
public:
    explicit LDomMemoryMap(std::vector<LDom> domains);

    bool valid() const noexcept;
    const std::vector<ConfigIssue>& issues() const noexcept;
    const std::vector<LDom>& domains() const noexcept;
    const LDom* find_domain(std::uint32_t domain_id) const noexcept;

    MemoryCheckResult check(const MemoryAccessRequest& request) const;

private:
    std::vector<LDom> domains_;
    std::vector<ConfigIssue> issues_;
};

enum class AsiDecisionKind : std::uint8_t {
    Allowed,
    RestrictedPrivilegeViolation,
    HypervisorOnlyViolation,
};

struct AsiAdjudication {
    AsiDecisionKind decision = AsiDecisionKind::Allowed;
    TrapKind trap = TrapKind::None;
    FaultReason reason = FaultReason::None;
    std::uint8_t asi = 0;
    bool nofault = false;
    std::string message;

    bool allowed() const noexcept {
        return decision == AsiDecisionKind::Allowed;
    }
};

class AsiMatrix {
public:
    AsiMatrix();
    explicit AsiMatrix(std::vector<std::uint8_t> hypervisor_only_asis);

    static AsiMatrix sun4v_default();

    bool is_restricted(std::uint8_t asi) const noexcept;
    bool is_hypervisor_only(std::uint8_t asi) const noexcept;
    bool is_no_fault(std::uint8_t asi) const noexcept;

    AsiAdjudication adjudicate(const PrivilegeState& privilege,
                               std::uint8_t asi,
                               bool write) const;

private:
    std::vector<std::uint8_t> hypervisor_only_asis_;
};

class PstateImage {
public:
    explicit constexpr PstateImage(std::uint64_t raw = 0) noexcept
        : raw_(raw) {}

    static constexpr PstateImage from_privilege(PrivilegeState state) noexcept {
        return PstateImage{state.pstate_priv ? PSTATE_PRIV_BIT : 0};
    }

    constexpr std::uint64_t raw() const noexcept { return raw_; }
    constexpr bool priv() const noexcept {
        return (raw_ & PSTATE_PRIV_BIT) != 0;
    }
    constexpr void set_priv(bool value) noexcept {
        if (value) {
            raw_ |= PSTATE_PRIV_BIT;
        } else {
            raw_ &= ~PSTATE_PRIV_BIT;
        }
    }
    constexpr PrivilegeState privilege() const noexcept {
        return PrivilegeState{priv(), false};
    }

private:
    std::uint64_t raw_;
};

class HpstateImage {
public:
    explicit constexpr HpstateImage(std::uint64_t raw = 0) noexcept
        : raw_(raw) {}

    static constexpr HpstateImage from_privilege(PrivilegeState state) noexcept {
        return HpstateImage{state.hpstate_hpriv ? HPSTATE_HPRIV_BIT : 0};
    }

    constexpr std::uint64_t raw() const noexcept { return raw_; }
    constexpr bool hpriv() const noexcept {
        return (raw_ & HPSTATE_HPRIV_BIT) != 0;
    }
    constexpr void set_hpriv(bool value) noexcept {
        if (value) {
            raw_ |= HPSTATE_HPRIV_BIT;
        } else {
            raw_ &= ~HPSTATE_HPRIV_BIT;
        }
    }
    constexpr PrivilegeState privilege() const noexcept {
        return PrivilegeState{false, hpriv()};
    }

private:
    std::uint64_t raw_;
};

struct TrapFrame {
    PstateImage tstate;
    HpstateImage htstate;
    PrivilegeState sealed_return_privilege{};
    TrapKind trap = TrapKind::None;
    FaultReason reason = FaultReason::None;
    std::uint64_t tpc = 0;
    std::uint64_t tnpc = 0;
    std::uint64_t sfar = 0;
    std::uint8_t level_before = 0;
    std::uint8_t level_after = 0;

    PrivilegeState return_privilege() const noexcept {
        return PrivilegeState{tstate.priv(), htstate.hpriv()};
    }
};

enum class TrapHandlerMode : std::uint8_t {
    ElevateToGuestSupervisor,
    ElevateToHypervisor,
};

struct TrapEntryResult {
    bool entered = false;
    bool red_state = false;
    std::uint8_t level_before = 0;
    std::uint8_t level_after = 0;
    std::size_t frame_index = static_cast<std::size_t>(-1);
    std::string message;
};

enum class SavedStateWriteResult : std::uint8_t {
    Written,
    DeniedHypervisorOnly,
    NoTrapFrame,
    RedState,
};

struct TrapReturnResult {
    bool completed = false;
    bool retried = false;
    bool red_state = false;
    std::uint64_t resume_pc = 0;
    std::uint8_t new_trap_level = 0;
    PrivilegeState restored_privilege{};
    std::optional<FaultInfo> security_fault;
    std::string message;
};

struct TrapEvent {
    std::uint64_t sequence = 0;
    TrapKind trap = TrapKind::None;
    FaultReason reason = FaultReason::None;
    std::uint8_t level_before = 0;
    std::uint8_t level_after = 0;
    std::uint64_t sfar = 0;
    bool entered_stack = false;
    bool red_state = false;
};

class TrapStack {
public:
    explicit TrapStack(std::uint8_t max_trap_level = MAX_TRAP_LEVEL);

    void reset() noexcept;

    std::uint8_t trap_level() const noexcept { return trap_level_; }
    std::uint8_t max_trap_level() const noexcept { return max_trap_level_; }
    bool red_state() const noexcept { return red_state_; }
    const PrivilegeState& privilege() const noexcept { return privilege_; }
    const std::vector<TrapFrame>& frames() const noexcept { return frames_; }
    const std::vector<TrapEvent>& events() const noexcept { return events_; }
    std::uint64_t sfar() const noexcept { return sfar_; }

    void set_privilege(PrivilegeState state) noexcept;
    void activate_user() noexcept { set_privilege(PrivilegeState::user()); }
    void activate_guest_supervisor() noexcept {
        set_privilege(PrivilegeState::guest_supervisor());
    }
    void activate_hypervisor() noexcept {
        set_privilege(PrivilegeState::hypervisor());
    }
    void set_sfar(std::uint64_t value) noexcept { sfar_ = value; }

    TrapEntryResult enter_synchronous_exception(
        TrapKind trap,
        FaultReason reason,
        std::uint64_t trap_pc,
        std::uint64_t next_pc,
        std::uint64_t fault_sfar,
        TrapHandlerMode mode = TrapHandlerMode::ElevateToGuestSupervisor);

    SavedStateWriteResult write_top_saved_hpriv(bool hpriv);

    TrapReturnResult done();
    TrapReturnResult retry();

private:
    TrapReturnResult complete_return(bool retry_instruction);
    void enter_red_state(FaultReason reason, std::uint64_t fault_sfar,
                         TrapKind trap = TrapKind::RedState);
    void record_event(TrapKind trap, FaultReason reason,
                      std::uint8_t before, std::uint8_t after,
                      std::uint64_t fault_sfar, bool entered_stack,
                      bool red_state);

    std::uint8_t max_trap_level_;
    std::uint8_t trap_level_ = 0;
    bool red_state_ = false;
    PrivilegeState privilege_{};
    std::uint64_t sfar_ = 0;
    std::uint64_t event_sequence_ = 0;
    std::vector<TrapFrame> frames_;
    std::vector<TrapEvent> events_;
};

struct AccessVerdict {
    bool allowed = false;
    bool red_state = false;
    std::optional<RaToPaMapping> mapping;
    std::optional<FaultInfo> fault;
    std::optional<AsiAdjudication> asi;
    std::optional<TrapEntryResult> trap_entry;
};

class Sun4vIsolationMonitor {
public:
    Sun4vIsolationMonitor(std::vector<LDom> domains,
                          AsiMatrix asi_matrix = AsiMatrix::sun4v_default(),
                          std::uint8_t max_trap_level = MAX_TRAP_LEVEL);

    const LDomMemoryMap& memory_map() const noexcept { return memory_map_; }
    LDomMemoryMap& memory_map() noexcept { return memory_map_; }
    const AsiMatrix& asi_matrix() const noexcept { return asi_matrix_; }
    AsiMatrix& asi_matrix() noexcept { return asi_matrix_; }
    const TrapStack& trap_stack() const noexcept { return trap_stack_; }
    TrapStack& trap_stack() noexcept { return trap_stack_; }

    AccessVerdict access(const MemoryAccessRequest& request);

private:
    TrapEntryResult raise_fault(const MemoryAccessRequest& request,
                                FaultInfo fault,
                                TrapHandlerMode mode);

    LDomMemoryMap memory_map_;
    AsiMatrix asi_matrix_;
    TrapStack trap_stack_;
};

std::string trap_kind_name(TrapKind kind);
std::string fault_reason_name(FaultReason reason);

} // namespace sun4v::isolation

#endif
