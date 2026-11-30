#pragma once

#include <cstdint>
#include <vector>

#include "capsule_audit/physical_memory.hpp"
#include "capsule_audit/types.hpp"

namespace capsule_audit {

// Logical, zero-copy view of the contiguous byte stream defined by an SG
// chain. Logical offsets map back to the underlying physical data blocks.
class GatheredStream {
public:
    GatheredStream(const IPhysicalMemory& memory,
                   const std::vector<SgBlock>& blocks,
                   std::uint64_t total_bytes);

    bool read(std::uint64_t logical_offset,
              std::size_t size,
              std::uint8_t* output) const;

    bool reassemble(std::vector<std::uint8_t>& output) const;

    std::uint64_t size() const noexcept { return total_bytes_; }

private:
    const IPhysicalMemory& memory_;
    const std::vector<SgBlock>& blocks_;
    std::uint64_t total_bytes_;
    std::vector<std::uint64_t> logical_starts_;
};

struct FmpItemRecord {
    std::uint32_t index = 0;
    PhysAddr capsule_relative_offset = 0;
    PhysRange item_range{};
    std::uint32_t header_version = 0;
    std::uint64_t image_size = 0;
    std::uint32_t update_image_index = 0;
};

struct CapsuleAuditReport {
    AuditStatus status = AuditStatus::Ok;
    Guid capsule_guid{};
    std::uint32_t flags = 0;
    std::uint32_t header_size = 0;
    std::uint64_t capsule_image_size = 0;
    bool is_fmp_capsule = false;
    std::vector<FmpItemRecord> fmp_items;
};

// Validates EFI_CAPSULE_HEADER conservation and, for an FMP capsule, every
// EFI_FIRMWARE_MANAGEMENT_CAPSULE_HEADER / image-header boundary.
CapsuleAuditReport audit_capsule(const IPhysicalMemory& memory,
                                 const SgWalkResult& walk,
                                 const std::vector<Guid>& allowed_guids,
                                 const AuditPolicy& policy);

}  // namespace capsule_audit
