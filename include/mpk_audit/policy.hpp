#ifndef MPK_AUDIT_POLICY_HPP
#define MPK_AUDIT_POLICY_HPP

#include <vector>

#include "page_table.hpp"
#include "scanner.hpp"
#include "types.hpp"

namespace mpk_audit {

// A controlled, whitelisted PKRU switch gate. The gate range is the only
// place where WRPKRU/XRSTOR may legally appear, and the PKRU state observed
// at its exit must equal expected_exit_pkru.
struct SwitchGate {
  AddressRange range{};
  Pkru expected_exit_pkru = Pkru::allowAll();
  bool check_exit = true;
};

// Multi-security-domain isolation policy supplied by the embedder.
struct AuditPolicy {
  std::vector<unsigned> trusted_pkeys;   // Privileged/confidential domains.
  std::vector<unsigned> sandbox_pkeys;   // Untrusted sandbox domains.
  unsigned key_pkey = 1;                 // Dedicated key-vault domain.
  std::vector<AddressRange> key_ranges;  // Sensitive key virtual ranges.
  std::vector<SwitchGate> gates;         // Whitelisted switch gates.
  Pkru sandbox_default_pkru = Pkru::allowAll();

  bool isTrustedPkey(unsigned key) const {
    return contains(trusted_pkeys, key);
  }

  bool isSandboxPkey(unsigned key) const {
    return contains(sandbox_pkeys, key);
  }

  std::vector<AddressRange> gateRanges() const {
    std::vector<AddressRange> ranges;
    ranges.reserve(gates.size());
    for (const SwitchGate& gate : gates) {
      ranges.push_back(gate.range);
    }
    return ranges;
  }

  bool inKeyRange(u64 address) const {
    for (const AddressRange& range : key_ranges) {
      if (range.contains(address)) {
        return true;
      }
    }
    return false;
  }

private:
  static bool contains(const std::vector<unsigned>& values, unsigned key) {
    for (unsigned value : values) {
      if (value == key) {
        return true;
      }
    }
    return false;
  }
};

} // namespace mpk_audit

#endif // MPK_AUDIT_POLICY_HPP
