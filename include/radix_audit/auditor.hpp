#pragma once

#include <cstdint>
#include <vector>

#include "radix_audit/memory.hpp"
#include "radix_audit/tables.hpp"
#include "radix_audit/types.hpp"

namespace radix_audit {

enum class TranslationStatus : uint8_t {
    NotMapped,
    InvalidConfiguration,
    Translated,
};

struct TranslationStep {
    uint32_t level = 0;
    uint64_t table_base = 0;
    uint64_t index = 0;
    uint64_t entry_address = 0;
    uint64_t raw_entry = 0;
    uint8_t table_nls = 0;
};

struct TranslationResult {
    TranslationStatus status = TranslationStatus::NotMapped;
    uint64_t virtual_address = 0;
    uint64_t physical_address = 0;
    uint64_t page_size = 0;
    uint32_t page_shift = 0;
    bool readable = false;
    bool writable = false;
    bool executable = false;
    bool privileged = false;
    std::vector<TranslationStep> steps;
    Report findings;
};

class RadixAuditor {
public:
    explicit RadixAuditor(AuditConfig config = {});

    const AuditConfig& config() const noexcept { return config_; }

    Report auditRootDescriptor(const RootDescriptor& root, uint64_t lpid,
                               uint32_t pid, const MemorySource& memory,
                               const PhysicalWhitelist& whitelist) const;

    Report auditPatbEntry(uint64_t lpid, const PatbEntry& patb,
                          const MemorySource& memory,
                          const PhysicalWhitelist& whitelist) const;

    Report auditPrtbEntry(uint64_t lpid, uint32_t pid,
                          const PrtbEntry& prtb, const MemorySource& memory,
                          const PhysicalWhitelist& whitelist) const;

    Report auditPid(uint64_t lpid, uint64_t patb_base, uint32_t pid,
                    const MemorySource& memory,
                    const PhysicalWhitelist& whitelist) const;

    Report auditPartition(uint64_t lpid, uint64_t patb_base,
                          const MemorySource& memory,
                          const PhysicalWhitelist& whitelist) const;

    TranslationResult translatePid(uint64_t lpid, uint64_t patb_base,
                                  uint32_t pid, uint64_t virtual_address,
                                  const MemorySource& memory,
                                  const PhysicalWhitelist& whitelist) const;

    TranslationResult translateRoot(const RootDescriptor& root,
                                    uint64_t virtual_address,
                                    const MemorySource& memory,
                                    const PhysicalWhitelist& whitelist,
                                    uint64_t lpid = 0,
                                    uint32_t pid = 0) const;

private:
    AuditConfig config_;
};

}  // namespace radix_audit
