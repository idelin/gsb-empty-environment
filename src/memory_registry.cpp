#include "rdma_guard/memory_registry.hpp"

#include <limits>

namespace rdma_guard {

uint32_t MemoryRegistry::add(const MrDescriptor& descriptor) {
    if (descriptor.length == 0) {
        return 0;
    }
    if (descriptor.base_address > std::numeric_limits<uint64_t>::max() - descriptor.length) {
        return 0;
    }

    uint32_t rkey = descriptor.rkey;
    if (rkey == 0) {
        do {
            rkey = next_auto_rkey_++;
            if (next_auto_rkey_ == 0) {
                next_auto_rkey_ = 0x00000100u;
            }
        } while (regions_.find(rkey) != regions_.end());
    } else if (regions_.find(rkey) != regions_.end()) {
        return 0;
    }

    MemoryRegion region;
    region.rkey = rkey;
    region.lkey = descriptor.lkey;
    region.base_address = descriptor.base_address;
    region.length = descriptor.length;
    region.access = descriptor.access;
    region.protection_domain = descriptor.protection_domain;
    region.name = descriptor.name;
    for (uint32_t qp : descriptor.bind_qps) {
        if (qp != 0 && qp <= kMaxQpNumber) {
            region.bound_qps.insert(qp);
        }
    }

    regions_.emplace(rkey, std::move(region));
    return rkey;
}

bool MemoryRegistry::remove(uint32_t rkey) {
    return regions_.erase(rkey) != 0;
}

bool MemoryRegistry::bindQp(uint32_t rkey, uint32_t qp_number) {
    if (qp_number == 0 || qp_number > kMaxQpNumber) {
        return false;
    }
    auto it = regions_.find(rkey);
    if (it == regions_.end()) {
        return false;
    }
    it->second.bound_qps.insert(qp_number);
    return true;
}

bool MemoryRegistry::unbindQp(uint32_t rkey, uint32_t qp_number) {
    auto it = regions_.find(rkey);
    if (it == regions_.end()) {
        return false;
    }
    return it->second.bound_qps.erase(qp_number) != 0;
}

const MemoryRegion* MemoryRegistry::findByRkey(uint32_t rkey) const {
    auto it = regions_.find(rkey);
    return it == regions_.end() ? nullptr : &it->second;
}

bool MemoryRegistry::isBoundToQp(const MemoryRegion& region, uint32_t qp_number) const {
    return region.bound_qps.find(qp_number) != region.bound_qps.end();
}

Reason MemoryRegistry::checkRange(const MemoryRegion& region, uint64_t virtual_address,
                                 uint32_t length, uint64_t& offset_in_region) const {
    if (virtual_address > std::numeric_limits<uint64_t>::max() - static_cast<uint64_t>(length)) {
        return Reason::AddressOverflow;
    }
    if (virtual_address < region.base_address) {
        return Reason::RangeOutOfBounds;
    }

    const uint64_t offset = virtual_address - region.base_address;
    if (offset > region.length) {
        return Reason::RangeOutOfBounds;
    }
    if (static_cast<uint64_t>(length) > region.length - offset) {
        return Reason::RangeOutOfBounds;
    }

    offset_in_region = offset;
    return Reason::Ok;
}

std::vector<MemoryRegion> MemoryRegistry::snapshot() const {
    std::vector<MemoryRegion> result;
    result.reserve(regions_.size());
    for (const auto& entry : regions_) {
        result.push_back(entry.second);
    }
    return result;
}

}  // namespace rdma_guard
