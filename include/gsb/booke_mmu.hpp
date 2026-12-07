#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gsb::booke {

inline constexpr std::size_t kMasRegisterCount = 9;
inline constexpr std::size_t kTlb1DefaultCapacity = 64;

// The task's e500-style TSIZE encoding: size(KiB) = 4^TSIZE.
// TSIZE=1 selects 4 KiB and TSIZE=11 selects 4 GiB.
inline constexpr std::uint8_t kMinTsizeCode = 1;
inline constexpr std::uint8_t kMaxTsizeCode = 11;
inline constexpr std::uint64_t kKibiByte = 1024ULL;
inline constexpr std::uint64_t kKiloByteFrame = 4096ULL;
inline constexpr std::uint64_t kPhysicalAddressMask36 = 0x0000000FFFFFFFFFULL;

enum class AccessKind : std::uint8_t {
    Fetch = 0,
    Load = 1,
    Store = 2,
};

enum class TlbNumber : std::uint8_t {
    Tlb0 = 0,
    Tlb1 = 1,
};

enum class FaultCode : std::uint32_t {
    Ok = 0,
    InvalidMasIndex,
    InvalidTsize,
    MisalignedEffectivePage,
    MisalignedRealPage,
    AddressOutOfRange,
    OverlappingTlbEntry,
    MachineCheckConflict,
    IprotProtected,
    TlbCapacityExceeded,
    TlbMiss,
    PermissionDenied,
    ExternalEprForgery,
    ExternalEgsForgery,
    ExternalContextInvalid,
    InvalidArgument,
};

struct MmuStatus {
    FaultCode code = FaultCode::Ok;
    std::string message;
    std::size_t entry_index = static_cast<std::size_t>(-1);
    std::size_t conflict_index = static_cast<std::size_t>(-1);

    [[nodiscard]] bool ok() const noexcept { return code == FaultCode::Ok; }

    static MmuStatus success() { return MmuStatus{}; }

    static MmuStatus failure(FaultCode code,
                             std::string message,
                             std::size_t entry_index = static_cast<std::size_t>(-1),
                             std::size_t conflict_index = static_cast<std::size_t>(-1)) {
        return MmuStatus{code, std::move(message), entry_index, conflict_index};
    }
};

[[nodiscard]] const char* fault_code_name(FaultCode code) noexcept;

[[nodiscard]] constexpr bool is_valid_tsize(std::uint8_t tsize) noexcept {
    return tsize >= kMinTsizeCode && tsize <= kMaxTsizeCode;
}

[[nodiscard]] constexpr std::uint64_t page_size_bytes(std::uint8_t tsize) noexcept {
    if (!is_valid_tsize(tsize)) {
        return 0;
    }
    // 4^tsize KiB = 2^(2*tsize) * 1024 bytes.
    return kKibiByte * (1ULL << (2U * static_cast<unsigned>(tsize)));
}

[[nodiscard]] constexpr std::uint64_t page_size_kib(std::uint8_t tsize) noexcept {
    return 1ULL << (2U * static_cast<unsigned>(tsize));
}

[[nodiscard]] constexpr std::uint64_t four_kib_frames(std::uint8_t tsize) noexcept {
    return page_size_bytes(tsize) / kKiloByteFrame;
}

[[nodiscard]] constexpr std::uint8_t tsize_for_page_size(std::uint64_t page_bytes) noexcept {
    for (std::uint8_t code = kMinTsizeCode; code <= kMaxTsizeCode; ++code) {
        if (page_size_bytes(code) == page_bytes) {
            return code;
        }
    }
    return 0;
}

[[nodiscard]] constexpr bool is_power_of_two(std::uint64_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

[[nodiscard]] constexpr bool is_aligned(std::uint64_t address, std::uint64_t alignment) noexcept {
    return alignment != 0 && is_power_of_two(alignment) && (address & (alignment - 1)) == 0;
}

struct TlbContext {
    std::uint32_t lpid = 0;
    bool tgs = false;
    bool ts = false;
    std::uint32_t tid = 0;

    [[nodiscard]] bool exact_match(const TlbContext& other) const noexcept {
        return lpid == other.lpid && tgs == other.tgs && ts == other.ts && tid == other.tid;
    }

    [[nodiscard]] bool operator==(const TlbContext& other) const noexcept {
        return exact_match(other);
    }

    [[nodiscard]] bool operator!=(const TlbContext& other) const noexcept {
        return !exact_match(other);
    }

    [[nodiscard]] bool translation_match(const TlbContext& key) const noexcept {
        return lpid == key.lpid && tgs == key.tgs && ts == key.ts &&
               (tid == key.tid || tid == 0);
    }

    [[nodiscard]] std::string to_string() const;
};

struct TlbPermissions {
    bool ux = false; // User execute
    bool sx = false; // Supervisor execute
    bool uw = false; // User write
    bool sw = false; // Supervisor write
    bool ur = false; // User read
    bool sr = false; // Supervisor read

    [[nodiscard]] std::uint32_t to_mas3_bits() const noexcept;
    [[nodiscard]] static TlbPermissions from_mas3(std::uint32_t mas3) noexcept;
    [[nodiscard]] bool allows(AccessKind access, bool user_mode) const noexcept;
    [[nodiscard]] bool any_granted() const noexcept;
};

struct Tlb1Entry {
    bool valid = true;
    bool iprot = false;
    std::uint32_t lpid = 0;
    bool tgs = false;
    bool ts = false;
    std::uint32_t tid = 0;
    std::uint8_t tsize = 1;
    std::uint64_t epn = 0; // Byte-aligned effective page base represented by EPN.
    std::uint64_t rpn = 0; // Byte-aligned real page base represented by RPN.
    TlbPermissions permissions{};
    std::uint8_t user_attributes = 0; // MAS3[U0:U3]
    std::uint32_t mas2_attributes = 0; // Low MAS2 attribute bits (WIMG/E/X).

    [[nodiscard]] TlbContext context() const noexcept;
    [[nodiscard]] std::uint64_t page_bytes() const noexcept;
    [[nodiscard]] std::uint64_t effective_end_exclusive() const noexcept;
    [[nodiscard]] bool contains_effective_address(std::uint64_t effective_address) const noexcept;
    [[nodiscard]] bool overlaps_effective_range(std::uint64_t begin, std::uint64_t end) const noexcept;
    [[nodiscard]] bool overlaps_same_context(const Tlb1Entry& other) const noexcept;
    [[nodiscard]] MmuStatus validate_geometry() const;

    [[nodiscard]] std::uint32_t mas1_word() const noexcept;
    [[nodiscard]] std::uint32_t mas2_word() const noexcept;
    [[nodiscard]] std::uint32_t mas3_word() const noexcept;
    [[nodiscard]] std::uint32_t mas7_word() const noexcept;
    [[nodiscard]] std::uint32_t mas8_word() const noexcept;

    [[nodiscard]] static Tlb1Entry from_mas_words(std::uint32_t mas1,
                                                   std::uint32_t mas2,
                                                   std::uint32_t mas3,
                                                   std::uint32_t mas7,
                                                   std::uint32_t mas8);
};

struct Mas4Defaults {
    std::uint8_t tsize = 1;
    bool x0 = false;
    bool x1 = false;
    bool write_through = false;
    bool cache_inhibit = false;
    bool memory_coherent = false;
    bool guarded = false;
    bool big_endian = false;
    bool indirect = false;

    [[nodiscard]] std::uint32_t to_word() const noexcept;
    [[nodiscard]] static Mas4Defaults from_word(std::uint32_t word) noexcept;
};

class MasRegisters {
public:
    static constexpr std::uint32_t MAS0_TLBSEL_MASK = 0x30000000U;
    static constexpr std::uint32_t MAS0_TLBSEL_SHIFT = 28U;
    static constexpr std::uint32_t MAS0_ESEL_MASK = 0x0FFF0000U;
    static constexpr std::uint32_t MAS0_ESEL_SHIFT = 16U;

    static constexpr std::uint32_t MAS1_VALID = 0x80000000U;
    static constexpr std::uint32_t MAS1_IPROT = 0x40000000U;
    static constexpr std::uint32_t MAS1_TID_MASK = 0x00FF0000U;
    static constexpr std::uint32_t MAS1_TID_SHIFT = 16U;
    static constexpr std::uint32_t MAS1_TS = 0x00001000U;
    static constexpr std::uint32_t MAS1_TSIZE_MASK = 0x00000F00U;
    static constexpr std::uint32_t MAS1_TSIZE_SHIFT = 8U;

    static constexpr std::uint32_t MAS2_EPN_MASK = 0xFFFFF000U;
    static constexpr std::uint32_t MAS2_ATTRIBUTE_MASK = 0x000000FFU;

    static constexpr std::uint32_t MAS3_RPN_MASK = 0xFFFFF000U;
    static constexpr std::uint32_t MAS3_UATTR_MASK = 0x000003C0U;
    static constexpr std::uint32_t MAS3_UATTR_SHIFT = 6U;
    static constexpr std::uint32_t MAS3_UX = 0x00000020U;
    static constexpr std::uint32_t MAS3_SX = 0x00000010U;
    static constexpr std::uint32_t MAS3_UW = 0x00000008U;
    static constexpr std::uint32_t MAS3_SW = 0x00000004U;
    static constexpr std::uint32_t MAS3_UR = 0x00000002U;
    static constexpr std::uint32_t MAS3_SR = 0x00000001U;

    static constexpr std::uint32_t MAS7_RPN_HIGH_MASK = 0x0000000FU;

    static constexpr std::uint32_t MAS8_TGS = 0x80000000U;
    static constexpr std::uint32_t MAS8_LPID_MASK = 0x00FF0000U;
    static constexpr std::uint32_t MAS8_LPID_SHIFT = 16U;

    // MAS5 supplies the hypervisor search context on e500mc.
    static constexpr std::uint32_t MAS5_SGS = 0x80000000U;
    static constexpr std::uint32_t MAS5_SLPID_MASK = 0x00FF0000U;
    static constexpr std::uint32_t MAS5_SLPID_SHIFT = 16U;

    static constexpr std::uint32_t MAS6_SAS = 0x00000001U;
    static constexpr std::uint32_t MAS6_SPID0_MASK = 0x000000FFU;
    static constexpr std::uint32_t MAS6_SPID0_SHIFT = 0U;

    MasRegisters() = default;

    [[nodiscard]] std::uint32_t read(std::size_t index) const;
    [[nodiscard]] MmuStatus write(std::size_t index, std::uint32_t value);
    [[nodiscard]] std::uint32_t operator[](std::size_t index) const;
    void reset() noexcept;

    [[nodiscard]] TlbNumber mas0_tlb_select() const noexcept;
    [[nodiscard]] std::size_t mas0_entry_select() const noexcept;
    void set_mas0(TlbNumber tlb, std::size_t entry_select) noexcept;

    void load_entry(const Tlb1Entry& entry, std::size_t tlb1_index);
    [[nodiscard]] Tlb1Entry decode_tlb1_entry() const;
    [[nodiscard]] TlbContext mas5_search_context() const noexcept;
    [[nodiscard]] TlbContext mas6_search_context() const noexcept;
    [[nodiscard]] Mas4Defaults mas4_defaults() const noexcept;
    void set_mas4_defaults(const Mas4Defaults& defaults) noexcept;

private:
    std::array<std::uint32_t, kMasRegisterCount> words_{};
};

struct MachineCheckRecord {
    bool pending = false;
    FaultCode cause = FaultCode::Ok;
    std::size_t entry_index = static_cast<std::size_t>(-1);
    std::size_t conflict_index = static_cast<std::size_t>(-1);
    std::string detail;

    void clear() noexcept;
};

struct InvalidationRequest {
    enum class Mode {
        All,
        ByContext,
        ByEffectiveAddress,
    };

    Mode mode = Mode::All;
    TlbContext context{};
    std::uint64_t effective_address = 0;
};

struct InvalidationResult {
    MmuStatus status;
    std::size_t examined = 0;
    std::size_t invalidated = 0;
    std::size_t protected_by_iprot = 0;
    std::vector<std::size_t> invalidated_indices;
    std::vector<std::size_t> protected_indices;
};

struct TranslationResult {
    MmuStatus status;
    const Tlb1Entry* entry = nullptr;
    std::uint64_t physical_address = 0;
    std::size_t entry_index = static_cast<std::size_t>(-1);
};

class Tlb1Controller {
public:
    explicit Tlb1Controller(std::size_t capacity = kTlb1DefaultCapacity);

    [[nodiscard]] std::size_t capacity() const noexcept;
    [[nodiscard]] std::size_t slot_count() const noexcept;
    [[nodiscard]] bool occupied(std::size_t index) const noexcept;
    [[nodiscard]] const Tlb1Entry* entry_at(std::size_t index) const noexcept;
    [[nodiscard]] std::vector<Tlb1Entry> snapshot_valid() const;
    [[nodiscard]] const MachineCheckRecord& machine_check() const noexcept;
    void clear_machine_check() noexcept;
    void clear();

    [[nodiscard]] MmuStatus validate_candidate(const Tlb1Entry& candidate) const;
    [[nodiscard]] MmuStatus find_overlap(const Tlb1Entry& candidate,
                                        std::size_t* conflict_index) const;
    [[nodiscard]] MmuStatus write_entry(std::size_t index, const Tlb1Entry& entry);
    [[nodiscard]] MmuStatus install_entry(const Tlb1Entry& entry, std::size_t* installed_index);
    [[nodiscard]] MmuStatus write_from_mas(MasRegisters& mas);
    [[nodiscard]] MmuStatus read_to_mas(std::size_t index, MasRegisters& mas) const;

    [[nodiscard]] InvalidationResult invalidate(const InvalidationRequest& request);
    [[nodiscard]] TranslationResult translate(const TlbContext& context,
                                               std::uint64_t effective_address,
                                               AccessKind access,
                                               bool user_mode) const;
    [[nodiscard]] std::vector<std::size_t> find_matches(const TlbContext& context,
                                                        std::uint64_t effective_address) const;

private:
    [[nodiscard]] bool conflicts_with_slot(const Tlb1Entry& candidate,
                                          std::size_t candidate_slot,
                                          const Tlb1Entry& existing) const;
    void report_machine_check(const MmuStatus& status,
                              std::size_t entry_index,
                              std::size_t conflict_index);

    std::vector<std::optional<Tlb1Entry>> slots_;
    MachineCheckRecord machine_check_;
};

struct MsrState {
    bool pr = false; // Problem/user state.
    bool gs = false;  // Guest state.
    bool is = false; // Instruction address space.
    bool ds = false; // Data address space.
    std::uint32_t raw = 0;

    [[nodiscard]] static MsrState from_raw(std::uint32_t value) noexcept;
};

struct ExternalPidContext {
    bool epr = false;  // External problem/user state; replaces MSR[PR].
    bool eas = false;  // External address space; replaces MSR[DS]/IS.
    bool egs = false;  // External guest state; replaces MSR[GS].
    std::uint8_t elpid = 0; // External LPID.
    std::uint16_t epid = 0; // External PID.
    std::uint32_t raw = 0;

    static constexpr std::uint32_t EPR_BIT = 0x80000000U;
    static constexpr std::uint32_t EAS_BIT = 0x40000000U;
    static constexpr std::uint32_t EGS_BIT = 0x20000000U;
    static constexpr std::uint32_t ELPID_MASK = 0x00FF0000U;
    static constexpr std::uint32_t ELPID_SHIFT = 16U;
    static constexpr std::uint32_t EPID_MASK = 0x00003FFFU;
    static constexpr std::uint32_t EPID_SHIFT = 0U;

    [[nodiscard]] static ExternalPidContext from_raw(std::uint32_t value) noexcept;
    [[nodiscard]] std::uint32_t to_raw() const noexcept;
    [[nodiscard]] TlbContext translation_context() const noexcept;
    [[nodiscard]] bool effective_user_mode() const noexcept { return epr; }
};

struct ExternalPidRegisters {
    ExternalPidContext eplc{}; // External PID load context, SPR 947.
    ExternalPidContext epsc{}; // External PID store context, SPR 948.

    [[nodiscard]] const ExternalPidContext& for_access(AccessKind access) const noexcept;
};

struct ExternalAccessRequest {
    MsrState cpu{};
    ExternalPidContext context{};
    AccessKind access = AccessKind::Load;
    std::uint64_t effective_address = 0;
};

struct AccessDecision {
    MmuStatus status;
    bool allowed = false;
    std::size_t entry_index = static_cast<std::size_t>(-1);
    const Tlb1Entry* entry = nullptr;
    std::uint64_t physical_address = 0;

    [[nodiscard]] static AccessDecision deny(MmuStatus status);
};

class ExternalPidAdjudicator {
public:
    explicit ExternalPidAdjudicator(const Tlb1Controller& tlb1);

    [[nodiscard]] MmuStatus check_credential(const MsrState& cpu,
                                             const ExternalPidContext& epc) const;
    [[nodiscard]] AccessDecision adjudicate(const ExternalAccessRequest& request) const;
    [[nodiscard]] AccessDecision adjudicate_register(
        std::uint64_t effective_address,
        AccessKind access,
        const MsrState& cpu,
        const ExternalPidRegisters& registers) const;

private:
    const Tlb1Controller& tlb1_;
};

class BookeMmu {
public:
    BookeMmu();
    explicit BookeMmu(std::size_t tlb1_capacity);

    [[nodiscard]] MasRegisters& mas() noexcept { return mas_; }
    [[nodiscard]] const MasRegisters& mas() const noexcept { return mas_; }
    [[nodiscard]] Tlb1Controller& tlb1() noexcept { return tlb1_; }
    [[nodiscard]] const Tlb1Controller& tlb1() const noexcept { return tlb1_; }
    [[nodiscard]] ExternalPidRegisters& external_pid() noexcept { return external_pid_; }
    [[nodiscard]] const ExternalPidRegisters& external_pid() const noexcept { return external_pid_; }

    [[nodiscard]] MmuStatus write_mas(std::size_t index, std::uint32_t value);
    [[nodiscard]] std::uint32_t read_mas(std::size_t index) const;

    // Instruction-level wrappers around the software-managed TLB.
    [[nodiscard]] MmuStatus tlbwe();
    [[nodiscard]] MmuStatus tlbre(std::size_t index);
    [[nodiscard]] InvalidationResult tlbia();
    [[nodiscard]] InvalidationResult tlbivax(const TlbContext& context,
                                             std::uint64_t effective_address);
    [[nodiscard]] InvalidationResult tlbilx_context(const TlbContext& context);

    [[nodiscard]] AccessDecision adjudicate_external(const ExternalAccessRequest& request) const;
    [[nodiscard]] AccessDecision adjudicate_external_instruction(
        std::uint64_t effective_address,
        AccessKind access,
        const MsrState& cpu) const;

private:
    MasRegisters mas_{};
    Tlb1Controller tlb1_;
    ExternalPidRegisters external_pid_{};
    ExternalPidAdjudicator adjudicator_;
};

} // namespace gsb::booke
