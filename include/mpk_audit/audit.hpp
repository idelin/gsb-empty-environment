#ifndef MPK_AUDIT_AUDIT_HPP
#define MPK_AUDIT_AUDIT_HPP

#include <sstream>
#include <string>
#include <vector>

#include "page_table.hpp"
#include "policy.hpp"
#include "scanner.hpp"
#include "virtual_memory.hpp"

namespace mpk_audit {

enum class FindingSeverity {
  kWarning = 0,
  kError = 1,
};

enum class FindingType {
  kWxorViolation = 0,       // Writable and executable sandbox page.
  kKeyPageDefaultPkey = 1,  // Sensitive key page left on PKEY 0.
  kKernelPkeyMisuse = 2,    // Supervisor page relying on user PKRU.
  kIllegalPkeyWrite = 3,    // PKRU-modifying instruction outside a gate.
  kGateNotRestored = 4,     // Gate exit PKRU leaks privileged permissions.
  kGateUnpairedSwitch = 5,  // Odd WRPKRU count inside a gate range.
};

struct Finding {
  FindingType type = FindingType::kIllegalPkeyWrite;
  FindingSeverity severity = FindingSeverity::kError;
  u64 address = 0;
  unsigned pkey = 0;
  std::string detail;
};

// Aggregates static isolation findings over a page-table configuration.
class Auditor {
public:
  Auditor(const AuditPolicy& policy, const IPageTableReader& reader,
          WalkConfig config)
      : policy_(policy), reader_(reader), config_(config) {}

  // Runs configuration checks for one resolved leaf page/region.
  void auditLeafConfig(const Translation& translation) {
    if (translation.status != TranslateStatus::kOk) {
      return;
    }

    checkWxor(translation);
    checkKeyPage(translation);
    checkKernelPkey(translation);
  }

  // Scans the executable bytes of one leaf and reports gate violations.
  void auditLeafCode(const Translation& translation,
                     const IByteSource& source) {
    if (translation.status != TranslateStatus::kOk || !translation.user ||
        !translation.executable) {
      return;
    }

    const u64 start = translation.virtual_address &
                      ~(translation.page_size - 1ULL);
    const u64 end = start + translation.page_size;
    const auto hits = scanVirtual(source, start, end,
                                  policy_.gateRanges());
    for (const SensitiveInstruction& hit : hits) {
      if (!hit.inside_gate) {
        reportIllegalWrite(hit);
      }
    }
  }

  // Heuristic + explicit check for a single controlled switch gate. The
  // observed exit PKRU is compared against the policy's expected state.
  void auditGate(const SwitchGate& gate, const IByteSource& source,
                 const Pkru* observed_exit) {
    const auto hits = scanVirtual(source, gate.range.start, gate.range.end,
                                  policy_.gateRanges());
    unsigned wrpkru_count = 0;
    for (const SensitiveInstruction& hit : hits) {
      if (hit.type == SensitiveOpType::kWrpkru) {
        ++wrpkru_count;
      }
    }

    if ((wrpkru_count % 2U) != 0U) {
      std::ostringstream stream;
      stream << "gate at 0x" << std::hex << gate.range.start
             << " contains " << std::dec << wrpkru_count
             << " WRPKRU (unpaired disable/restore)";
      add(FindingType::kGateUnpairedSwitch, FindingSeverity::kWarning,
          gate.range.start, 0, stream.str());
    }

    if (gate.check_exit && observed_exit != nullptr) {
      checkGateRestoration(gate, *observed_exit);
    }
  }

  // Convenience driver over an explicit set of leaf base addresses.
  std::vector<Finding> runFullAudit(const std::vector<u64>& leaf_bases,
                                    const SparsePhysicalMemory& memory) {
    SparseVirtualByteSource local_source(memory, reader_, config_);
    std::vector<u64> seen;

    for (u64 base : leaf_bases) {
      const Translation translation = translate(reader_, config_, base);
      if (translation.status != TranslateStatus::kOk) {
        continue;
      }
      const u64 aligned = base & ~(translation.page_size - 1ULL);
      if (contains(seen, aligned)) {
        continue;
      }
      seen.push_back(aligned);
      auditLeafConfig(translation);
      auditLeafCode(translation, local_source);
    }

    for (const SwitchGate& gate : policy_.gates) {
      auditGate(gate, local_source, nullptr);
    }

    return findings_;
  }

  const std::vector<Finding>& findings() const noexcept { return findings_; }

  // Appends an explicit gate-exit PKRU observation to the findings.
  void checkGateRestoration(const SwitchGate& gate,
                            const Pkru& observed_exit) {
    for (unsigned key = 0; key < static_cast<unsigned>(kPkeyCount); ++key) {
      const bool privileged = policy_.isTrustedPkey(key) ||
                              key == policy_.key_pkey;
      if (!privileged) {
        continue;
      }
      const bool access_open = !observed_exit.accessDisabled(key);
      const bool write_open = !observed_exit.writeDisabled(key);
      if (access_open && write_open) {
        std::ostringstream stream;
        stream << "gate exit leaves privileged PKEY " << key
               << " with AD=0 WD=0 (raw PKRU 0x" << std::hex
               << observed_exit.raw() << ")";
        add(FindingType::kGateNotRestored, FindingSeverity::kError,
            gate.range.start, key, stream.str());
      }
    }
  }

private:
  static bool contains(const std::vector<u64>& values, u64 value) {
    for (u64 existing : values) {
      if (existing == value) {
        return true;
      }
    }
    return false;
  }

  void add(FindingType type, FindingSeverity severity, u64 address,
           unsigned pkey, const std::string& detail) {
    Finding finding;
    finding.type = type;
    finding.severity = severity;
    finding.address = address;
    finding.pkey = pkey;
    finding.detail = detail;
    findings_.push_back(finding);
  }

  void checkWxor(const Translation& translation) {
    if (translation.user && translation.executable &&
        translation.writable) {
      std::ostringstream stream;
      stream << "sandbox page at 0x" << std::hex
             << (translation.virtual_address & ~(translation.page_size - 1ULL))
             << " is writable and executable (W^X violation)";
      add(FindingType::kWxorViolation, FindingSeverity::kError,
          translation.virtual_address, translation.pkey, stream.str());
    }
  }

  void checkKeyPage(const Translation& translation) {
    if (policy_.inKeyRange(translation.virtual_address) &&
        translation.pkey == 0U) {
      std::ostringstream stream;
      stream << "sensitive key page at 0x" << std::hex
             << translation.virtual_address
             << " falls back to default PKEY 0";
      add(FindingType::kKeyPageDefaultPkey, FindingSeverity::kError,
          translation.virtual_address, translation.pkey, stream.str());
    }
  }

  void checkKernelPkey(const Translation& translation) {
    if (!translation.user && translation.pkey != 0U) {
      std::ostringstream stream;
      stream << "supervisor page at 0x" << std::hex
             << translation.virtual_address << " uses PKEY "
             << std::dec << translation.pkey
             << " but PKRU does not isolate kernel accesses";
      add(FindingType::kKernelPkeyMisuse, FindingSeverity::kError,
          translation.virtual_address, translation.pkey, stream.str());
    }
  }

  void reportIllegalWrite(const SensitiveInstruction& hit) {
    const char* name = "WRPKRU";
    if (hit.type == SensitiveOpType::kXrstor) {
      name = "XRSTOR";
    } else if (hit.type == SensitiveOpType::kXrstors) {
      name = "XRSTORS";
    }

    std::ostringstream stream;
    stream << name << " at 0x" << std::hex << hit.virtual_address
           << " (core 0x" << hit.core_address << std::dec
           << ", prefix bytes " << hit.prefix_length
           << ") lies outside any switch gate";
    add(FindingType::kIllegalPkeyWrite, FindingSeverity::kError,
        hit.virtual_address, 0, stream.str());
  }

  const AuditPolicy& policy_;
  const IPageTableReader& reader_;
  WalkConfig config_;
  std::vector<Finding> findings_;
};

} // namespace mpk_audit

#endif // MPK_AUDIT_AUDIT_HPP
