#include "pku_audit/pku_audit.h"

#include <algorithm>

namespace pku_audit {

const char* to_string(GadgetKind kind) {
    switch (kind) {
        case GadgetKind::Wrpkru: return "WRPKRU";
        case GadgetKind::Xrstor: return "XRSTOR";
        case GadgetKind::Xrstor64: return "XRSTOR64";
        case GadgetKind::Xrstors: return "XRSTORS";
    }
    return "UNKNOWN";
}

// ---------------------------------------------------------------------------
// CallGateWhitelist
// ---------------------------------------------------------------------------

void CallGateWhitelist::add(std::size_t offset) {
    add_range(offset, offset + 1u);
}

void CallGateWhitelist::add_range(std::size_t begin, std::size_t end) {
    if (begin < end) {
        ranges_.emplace_back(begin, end);
    }
}

bool CallGateWhitelist::contains(std::size_t offset) const {
    for (const auto& range : ranges_) {
        if (offset >= range.first && offset < range.second) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Bytecode gadget scanner
// ---------------------------------------------------------------------------

namespace {

constexpr std::uint8_t kRexPrefixLo = 0x40u;
constexpr std::uint8_t kRexPrefixHi = 0x4Fu;
constexpr std::uint8_t kRexWBit = 0x08u;

bool is_rex(std::uint8_t byte) {
    return byte >= kRexPrefixLo && byte <= kRexPrefixHi;
}

// ModRM reg field (bits 5:3).
std::uint8_t modrm_reg(std::uint8_t modrm) {
    return static_cast<std::uint8_t>((modrm >> 3u) & 0x7u);
}

}  // namespace

ScanResult scan_executable(const std::uint8_t* code, std::size_t size,
                           const CallGateWhitelist& whitelist) {
    ScanResult result;
    if (code == nullptr) {
        return result;
    }

    auto record = [&](std::size_t offset, std::size_t length, GadgetKind kind) {
        GadgetHit hit{offset, length, kind, whitelist.contains(offset)};
        result.hits.push_back(hit);
        if (!hit.whitelisted) {
            result.violations.push_back(hit);
        }
    };

    // True when offset i-1 started a REX-prefixed hit already reported, so a
    // jump landing on the opcode byte of that same instruction is not
    // double-reported.
    bool prev_was_rex_hit = false;

    for (std::size_t i = 0; i < size; ++i) {
        bool rex_hit_here = false;

        // WRPKRU: 0F 01 EF (exact, no prefix accepted).
        if (size - i >= 3u && code[i] == 0x0Fu && code[i + 1u] == 0x01u &&
            code[i + 2u] == 0xEFu) {
            record(i, 3u, GadgetKind::Wrpkru);
        }

        // Optional REX prefix before the 0F escape opcode.
        std::size_t op = i;
        bool rex_w = false;
        if (is_rex(code[op])) {
            rex_w = (code[op] & kRexWBit) != 0u;
            ++op;
        }
        if (op < size && size - op >= 3u && code[op] == 0x0Fu) {
            const std::uint8_t opcode = code[op + 1u];
            const std::uint8_t modrm = code[op + 2u];
            // XRSTOR / XRSTOR64: 0F AE /5.
            if (opcode == 0xAEu && modrm_reg(modrm) == 5u &&
                !(op == i && prev_was_rex_hit)) {
                const std::size_t length = (op - i) + 3u;
                record(i, length,
                       rex_w ? GadgetKind::Xrstor64 : GadgetKind::Xrstor);
                rex_hit_here = op != i;
            }
            // XRSTORS: 0F C7 /3.
            if (opcode == 0xC7u && modrm_reg(modrm) == 3u &&
                !(op == i && prev_was_rex_hit)) {
                const std::size_t length = (op - i) + 3u;
                record(i, length, GadgetKind::Xrstors);
                rex_hit_here = op != i;
            }
        }

        prev_was_rex_hit = rex_hit_here;
    }
    return result;
}

// ---------------------------------------------------------------------------
// Page-table / PKEY mapping audit
// ---------------------------------------------------------------------------

namespace {

bool contains_addr(const PageMapping& page, std::uint64_t addr) {
    return page.size != 0u && addr >= page.base &&
           (addr - page.base) < page.size;
}

}  // namespace

std::vector<PageAuditIssue> audit_page_mappings(
    const std::vector<PageMapping>& pages,
    const std::vector<std::uint64_t>& call_gate_addrs) {
    std::vector<PageAuditIssue> issues;

    for (std::size_t idx = 0; idx < pages.size(); ++idx) {
        const PageMapping& page = pages[idx];
        const bool writable = (page.perms & kPermWrite) != 0u;
        const bool executable = (page.perms & kPermExec) != 0u;

        if (page.pkey > kMaxPkey) {
            issues.push_back(PageAuditIssue{
                idx, page.base, "pkey-out-of-range: PKEY must be in [0, 15]"});
        }

        bool hosts_call_gate = false;
        for (const std::uint64_t gate : call_gate_addrs) {
            if (contains_addr(page, gate)) {
                hosts_call_gate = true;
                break;
            }
        }
        if (hosts_call_gate) {
            if (!executable) {
                issues.push_back(PageAuditIssue{
                    idx, page.base,
                    "call-gate-page-not-executable: trusted call gate page "
                    "must be executable"});
            }
            if (writable) {
                issues.push_back(PageAuditIssue{
                    idx, page.base,
                    "call-gate-page-writable: W^X violation on trusted call "
                    "gate page"});
            }
        }

        if (page.secret && page.pkey == 0u) {
            issues.push_back(PageAuditIssue{
                idx, page.base,
                "secret-domain-default-pkey: confidential domain must not "
                "use default PKEY 0"});
        }

        if (executable && writable && !page.privileged) {
            issues.push_back(PageAuditIssue{
                idx, page.base,
                "sandbox-code-writable: unprivileged code page must not be "
                "writable (self-modifying code could plant WRPKRU)"});
        }
    }
    return issues;
}

// ---------------------------------------------------------------------------
// PKRU domain-switch state machine
// ---------------------------------------------------------------------------

std::vector<SwitchIssue> validate_domain_switch(
    const std::vector<SwitchEvent>& events,
    const std::vector<std::uint8_t>& secret_pkeys,
    std::uint32_t caller_pkru) {
    std::vector<SwitchIssue> issues;

    Pkru current(0u);
    const Pkru least_privilege(caller_pkru);
    // Set when a SetPkru exposed any secret PKEY beyond the caller's
    // least-privilege value and no ClearSensitiveRegisters has happened
    // since.
    bool sensitive_exposure_pending = false;

    for (std::size_t step = 0; step < events.size(); ++step) {
        const SwitchEvent& event = events[step];
        switch (event.type) {
            case SwitchEvent::Type::SetPkru: {
                current = Pkru(event.pkru_value);
                for (const std::uint8_t pkey : secret_pkeys) {
                    const bool more_permissive =
                        (!current.ad(pkey) && least_privilege.ad(pkey)) ||
                        (!current.wd(pkey) && least_privilege.wd(pkey));
                    if (more_permissive) {
                        sensitive_exposure_pending = true;
                    }
                }
                break;
            }
            case SwitchEvent::Type::ClearSensitiveRegisters:
                sensitive_exposure_pending = false;
                break;
            case SwitchEvent::Type::EnterUntrusted:
                for (const std::uint8_t pkey : secret_pkeys) {
                    if (!current.ad(pkey)) {
                        issues.push_back(SwitchIssue{
                            step, "enter-untrusted-missing-ad: AD=1 not set "
                                  "for secret PKEY " +
                                      std::to_string(pkey)});
                    }
                    if (!current.wd(pkey)) {
                        issues.push_back(SwitchIssue{
                            step, "enter-untrusted-missing-wd: WD=1 not set "
                                  "for secret PKEY " +
                                      std::to_string(pkey)});
                    }
                }
                break;
            case SwitchEvent::Type::ReturnToCaller:
                if (current.value() != caller_pkru) {
                    issues.push_back(SwitchIssue{
                        step, "return-not-least-privilege: PKRU not restored "
                              "to caller least-privilege value"});
                }
                if (sensitive_exposure_pending) {
                    issues.push_back(SwitchIssue{
                        step, "return-without-register-clear: sensitive "
                              "registers not cleared after secret exposure"});
                }
                break;
        }
    }
    return issues;
}

}  // namespace pku_audit
