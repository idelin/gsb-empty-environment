// pku_audit: zero-dependency Intel MPK/PKU pre-load security audit library.
//
// Embeddable in an in-process sandbox isolation loader (ERIM/Donky style).
// Provides:
//   1. Sliding-window byte scanner for WRPKRU / XRSTOR(64) / XRSTORS gadgets
//      in untrusted x86-64 executable segments, checked against a trusted
//      call-gate whitelist.
//   2. Page-table / PKEY mapping audit (W^X for call-gate pages, no PKEY 0
//      for confidential domains, no writable unprivileged code pages).
//   3. PKRU state-machine validation of domain-switch sequences.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace pku_audit {

// ---------------------------------------------------------------------------
// 1. Bytecode gadget scanner
// ---------------------------------------------------------------------------

enum class GadgetKind {
    Wrpkru,    // 0F 01 EF
    Xrstor,    // 0F AE /5
    Xrstor64,  // REX.W + 0F AE /5
    Xrstors,   // [REX] + 0F C7 /3
};

const char* to_string(GadgetKind kind);

struct GadgetHit {
    std::size_t offset;      // offset of the first instruction byte (incl. REX)
    std::size_t length;      // instruction length in bytes
    GadgetKind kind;
    bool whitelisted;        // offset is inside a registered call gate
};

struct ScanResult {
    std::vector<GadgetHit> hits;
    std::vector<GadgetHit> violations;  // hits outside the whitelist
    bool clean() const { return violations.empty(); }
};

// Registry of trusted call-gate offsets (half-open ranges [begin, end)).
class CallGateWhitelist {
public:
    void add(std::size_t offset);
    void add_range(std::size_t begin, std::size_t end);
    bool contains(std::size_t offset) const;

private:
    std::vector<std::pair<std::size_t, std::size_t>> ranges_;
};

// Scans every byte offset of `code` (all aligned and misaligned landing
// points). Every gadget whose instruction start is not whitelisted is a
// violation.
ScanResult scan_executable(const std::uint8_t* code, std::size_t size,
                           const CallGateWhitelist& whitelist);

// ---------------------------------------------------------------------------
// 2. Page-table / PKEY mapping audit
// ---------------------------------------------------------------------------

enum PagePerm : std::uint8_t {
    kPermRead = 1u << 0u,
    kPermWrite = 1u << 1u,
    kPermExec = 1u << 2u,
};

constexpr std::uint8_t kMaxPkey = 15u;

struct PageMapping {
    std::uint64_t base = 0;        // virtual address of the mapping
    std::uint64_t size = 0;        // mapping length in bytes
    std::uint8_t perms = 0;        // bitmask of PagePerm
    std::uint8_t pkey = 0;         // 4-bit protection key (0-15)
    bool secret = false;           // belongs to a confidential data domain
    bool privileged = false;       // trusted-domain (call gate) code/data
};

struct PageAuditIssue {
    std::size_t page_index;
    std::uint64_t base;
    std::string rule;
};

// Enforces:
//   - PKEY must be in [0, 15].
//   - Pages containing a trusted call gate must be executable and not
//     writable (W^X).
//   - Confidential (secret) data domains must not use the default PKEY 0.
//   - Unprivileged sandbox code pages must not be writable (blocks runtime
//     self-modifying code that could plant WRPKRU).
std::vector<PageAuditIssue> audit_page_mappings(
    const std::vector<PageMapping>& pages,
    const std::vector<std::uint64_t>& call_gate_addrs);

// ---------------------------------------------------------------------------
// 3. PKRU domain-switch state machine
// ---------------------------------------------------------------------------

// 32-bit PKRU register: 2 bits per PKEY, bit 2k = AD, bit 2k+1 = WD.
class Pkru {
public:
    explicit Pkru(std::uint32_t value = 0u) : value_(value) {}
    bool ad(std::uint8_t pkey) const {
        return ((value_ >> (2u * pkey)) & 1u) != 0u;
    }
    bool wd(std::uint8_t pkey) const {
        return ((value_ >> (2u * pkey + 1u)) & 1u) != 0u;
    }
    std::uint32_t value() const { return value_; }

private:
    std::uint32_t value_;
};

struct SwitchEvent {
    enum class Type {
        SetPkru,                   // WRPKRU with `pkru_value`
        ClearSensitiveRegisters,   // caller-saved regs holding keys wiped
        EnterUntrusted,            // transfer control into the sandbox domain
        ReturnToCaller,            // leave trusted domain back to the caller
    };
    Type type;
    std::uint32_t pkru_value = 0;  // only for SetPkru

    static SwitchEvent set_pkru(std::uint32_t value) {
        return SwitchEvent{Type::SetPkru, value};
    }
    static SwitchEvent clear_sensitive_registers() {
        return SwitchEvent{Type::ClearSensitiveRegisters, 0};
    }
    static SwitchEvent enter_untrusted() {
        return SwitchEvent{Type::EnterUntrusted, 0};
    }
    static SwitchEvent return_to_caller() {
        return SwitchEvent{Type::ReturnToCaller, 0};
    }
};

struct SwitchIssue {
    std::size_t step;   // index of the offending event
    std::string rule;
};

// Validates a domain-switch event sequence:
//   - Before EnterUntrusted, every secret PKEY must have AD=1 and WD=1.
//   - At ReturnToCaller, PKRU must be restored to `caller_pkru` (least
//     privilege) and sensitive registers must have been cleared after the
//     last exposure of any secret PKEY.
std::vector<SwitchIssue> validate_domain_switch(
    const std::vector<SwitchEvent>& events,
    const std::vector<std::uint8_t>& secret_pkeys,
    std::uint32_t caller_pkru = 0u);

}  // namespace pku_audit
