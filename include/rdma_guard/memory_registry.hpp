#pragma once

#include "rdma_guard/types.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rdma_guard {

struct MemoryRegion {
    uint32_t rkey = 0;
    uint32_t lkey = 0;
    uint64_t base_address = 0;
    uint64_t length = 0;
    uint32_t access = kAccessNone;
    uint32_t protection_domain = 0;
    std::string name;
    std::unordered_set<uint32_t> bound_qps;
};

// R_Key -> registered memory region table with explicit QP bindings.
class MemoryRegistry {
public:
    MemoryRegistry() = default;

    // Registers a region. Returns the assigned R_Key, or 0 on invalid
    // descriptor / duplicate explicit R_Key.
    uint32_t add(const MrDescriptor& descriptor);

    bool remove(uint32_t rkey);

    bool bindQp(uint32_t rkey, uint32_t qp_number);
    bool unbindQp(uint32_t rkey, uint32_t qp_number);

    const MemoryRegion* findByRkey(uint32_t rkey) const;
    bool isBoundToQp(const MemoryRegion& region, uint32_t qp_number) const;

    // Validates that [virtual_address, virtual_address + length) is fully
    // contained in the region. On success returns Reason::Ok and writes the
    // byte offset from the region base.
    Reason checkRange(const MemoryRegion& region, uint64_t virtual_address,
                      uint32_t length, uint64_t& offset_in_region) const;

    size_t size() const noexcept { return regions_.size(); }
    std::vector<MemoryRegion> snapshot() const;

private:
    std::unordered_map<uint32_t, MemoryRegion> regions_;
    uint32_t next_auto_rkey_ = 0x00000100u;
};

}  // namespace rdma_guard
