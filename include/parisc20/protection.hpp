#ifndef PARISC20_PROTECTION_HPP
#define PARISC20_PROTECTION_HPP

#include <array>
#include <cstdint>
#include <vector>

// HP PA-RISC 2.0 space segmentation and protection-identifier arbitration.
//
// The model is split into two cooperating units:
//   * SpaceUnit owns the eight space registers (SR0-SR7), global virtual
//     address (GVA) synthesis and the MTSP privilege gate for SR5-SR7.
//   * ProtectionUnit owns PSW.P, the four PID registers, the TLB array and
//     every access-right / gateway arbitration decision.
//
// All arbitration is non-throwing and returns an explicit TrapCode so the
// behaviour is deterministic and easy to assert from a verification harness.

namespace parisc20 {

inline constexpr unsigned kSpaceRegisterCount = 8;   // SR0..SR7
inline constexpr unsigned kPidSlotCount = 4;         // PID1..PID4
inline constexpr unsigned kAidBits = 31;             // TLB access identifier
inline constexpr unsigned kArBits = 7;               // TLB access rights
inline constexpr unsigned kMinPrivilegeLevel = 0;    // highest privilege
inline constexpr unsigned kMaxPrivilegeLevel = 3;    // lowest privilege

inline constexpr std::uint32_t kAidMask = (1u << kAidBits) - 1u;  // 0x7FFFFFFF
inline constexpr std::uint8_t kArMask = (1u << kArBits) - 1u;     // 0x7F

// PA-RISC privilege levels are numerically inverted: 0 is the most
// privileged and 3 is the least privileged. "Elevation" therefore means
// moving to a numerically smaller privilege level.
enum class PrivilegeLevel : std::uint8_t {
    Kernel = 0,
    PL1 = 1,
    PL2 = 2,
    User = 3,
};

enum class AccessType : std::uint8_t {
    Read = 0,
    Write = 1,
    Execute = 2,
};

// Every denied arbitration maps to a stable trap reason. Ok means permitted.
enum class TrapCode : std::uint8_t {
    Ok = 0,
    InvalidSpaceRegister,   // SR index outside 0..7
    InvalidPrivilegeLevel,  // PL outside 0..3
    InvalidAccessType,      // access type outside Read/Write/Execute
    InvalidAccessRights,    // malformed 7-bit AR value (e.g. PL1 > PL2)
    TlbMiss,                // no TLB entry covers the supplied space
    PrivilegeViolation,     // current PL is outside the page's PL window
    TypeNotReadable,        // AR type does not grant read
    TypeNotWritable,        // AR type does not grant write
    TypeNotExecutable,      // AR type does not grant execute
    GatewayOnNormalAccess,  // gateway page reached without GATEWAY
    AidMismatch,            // PSW.P on and no PID slot matched the AID
    WriteDisabled,          // matched PID slot carried Write-Disable
    GatewayNotType4_7,      // target page is not a gateway (AR type < 4)
    GatewayPlWindowViolation, // PL2 >= current PL >= PL1 was not satisfied
    PrivilegedSrWrite,      // MTSP to SR5..SR7 from a non-zero PL
};

struct AccessResult {
    TrapCode trap = TrapCode::Ok;
    std::uint8_t matched_pid = 0; // 1..4 when a PID slot matched, else 0

    bool allowed() const noexcept { return trap == TrapCode::Ok; }
    explicit operator bool() const noexcept { return allowed(); }
};

// A global virtual address keeps the space identifier and the 64-bit offset
// side by side. PA-RISC 2.0 widens the offset beyond what fits in a single
// 64-bit word together with the space id, so carrying both fields explicitly
// preserves every synthesised value. to_canonical() packs the architecturally
// defined subset (30 space bits + 34 offset bits) into one 64-bit word.
struct GlobalVirtualAddress {
    std::uint32_t space_id = 0;
    std::uint64_t offset = 0;

    std::uint64_t to_canonical() const noexcept;
};

// Seven-bit TLB access rights: type in bits 6..4, PL1 in bits 3..2 and
// PL2 in bits 1..0. Types 4..7 are gateway pages; PL1 is the target (more
// privileged) gateway level and PL2 the window ceiling.
struct AccessRights {
    std::uint8_t type = 0; // 0..7
    std::uint8_t pl1 = 0;  // 0..3, target gateway privilege
    std::uint8_t pl2 = 0;  // 0..3, window ceiling, pl2 >= pl1

    std::uint8_t encode() const noexcept;
    static AccessRights decode(std::uint8_t raw) noexcept;
    bool valid() const noexcept;
    bool is_gateway() const noexcept { return type >= 4; }

    bool permits(AccessType access) const noexcept;
};

struct TlbEntry {
    std::uint32_t space_id = 0;   // tag: space identifier
    std::uint64_t page_base = 0;  // tag: offset of the page base
    std::uint64_t page_size = 4096;
    std::uint32_t aid = 0;        // 31-bit access identifier (0 = public)
    AccessRights rights{};

    bool covers(const GlobalVirtualAddress& gva) const noexcept;
};

// PID1..PID4: each slot holds an AID to match against the TLB entry and a
// Write-Disable bit. A slot whose AID is zero never matches anything because
// AID zero pages are public and bypass the PID array entirely.
struct PidSlot {
    std::uint32_t aid = 0;
    bool write_disable = false;
};

// Owns SR0-SR7, GVA synthesis and the MTSP privilege rule.
class SpaceUnit {
public:
    SpaceUnit() = default;

    // Direct, unchecked initialization helper (model reset / context load).
    void set_space_register(unsigned index, std::uint32_t value);
    std::uint32_t space_register(unsigned index) const;

    // MTSP: write SR<index>. Writes to SR5..SR7 at a non-zero privilege level
    // are rejected with PrivilegedSrWrite and leave the register untouched.
    TrapCode mtsp(unsigned index, std::uint32_t value,
                  PrivilegeLevel current_pl);

    // Choose the space register for a memory reference. An explicit 3-bit
    // instruction space field selects SR0..SR7 directly; otherwise the top
    // two bits of the 64-bit offset implicitly select SR0..SR3.
    TrapCode select(std::uint64_t offset, bool has_explicit_space,
                    unsigned explicit_space, unsigned& selected_sr) const;

    // Synthesize a global virtual address from an offset and the chosen SR.
    TrapCode synthesize(std::uint64_t offset, bool has_explicit_space,
                        unsigned explicit_space,
                        GlobalVirtualAddress& gva) const;

private:
    std::array<std::uint32_t, kSpaceRegisterCount> space_registers_{};
};

// Owns PSW.P, PID1..PID4, the TLB and all protection arbitration.
class ProtectionUnit {
public:
    ProtectionUnit() = default;

    void set_psw_p(bool enabled) noexcept { psw_p_ = enabled; }
    bool psw_p() const noexcept { return psw_p_; }

    void set_pid(unsigned one_based_index, const PidSlot& slot);
    const PidSlot& pid(unsigned one_based_index) const;

    void install_tlb(const TlbEntry& entry);
    void clear_tlb() noexcept { tlb_.clear(); }
    std::size_t tlb_size() const noexcept { return tlb_.size(); }

    // Arbitrate an ordinary load/store/instruction fetch. Returns Ok with the
    // matched PID slot (1..4) when permitted, otherwise a trap reason.
    AccessResult check(const GlobalVirtualAddress& gva, AccessType access,
                       PrivilegeLevel current_pl) const;

    // GATEWAY instruction against a gateway page. On success the caller
    // lowers its privilege to target_pl (= PL1). Ordinary branches must use
    // ordinary_transfer() instead and can never gain privilege.
    TrapCode gateway_enter(const GlobalVirtualAddress& gva,
                           PrivilegeLevel current_pl,
                           PrivilegeLevel& target_pl) const;

    // Plain branch or instruction fetch through a gateway page. The branch is
    // refused and the privilege level stays unchanged.
    TrapCode ordinary_transfer(const GlobalVirtualAddress& gva,
                               PrivilegeLevel current_pl) const;

private:
    const TlbEntry* lookup(const GlobalVirtualAddress& gva) const;
    AccessResult evaluate_pid(const TlbEntry& entry,
                              AccessType access) const;

    bool psw_p_ = true;
    std::array<PidSlot, kPidSlotCount> pids_{};
    std::vector<TlbEntry> tlb_{};
};

} // namespace parisc20

#endif // PARISC20_PROTECTION_HPP
