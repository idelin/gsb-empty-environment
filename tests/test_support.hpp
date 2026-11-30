#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

#include "capsule_audit/capsule_audit.hpp"
#include "capsule_audit/types.hpp"

namespace test_support {

using capsule_audit::AuditPolicy;
using capsule_audit::AuditStatus;
using capsule_audit::CAPSULE_FLAGS_PERSIST_ACROSS_RESET;
using capsule_audit::CAPSULE_FLAGS_INITIATE_RESET;
using capsule_audit::CAPSULE_HEADER_SIZE;
using capsule_audit::fmp_capsule_guid;
using capsule_audit::Guid;
using capsule_audit::IPhysicalMemory;
using capsule_audit::MemoryRegion;
using capsule_audit::PhysAddr;
using capsule_audit::PhysRange;
using capsule_audit::PlatformLayout;
using capsule_audit::RegionType;
using capsule_audit::SG_DESCRIPTOR_SIZE;

// Sparse physical-address space assembled from disjoint, explicitly backed
// regions. Reads outside any region fail, emulating MMIO/unmapped pages.
class SimMemory final : public IPhysicalMemory {
public:
    void allocate(PhysAddr address, std::vector<std::uint8_t> data) {
        if (data.empty()) {
            return;
        }
        for (const Region& region : regions_) {
            PhysRange incoming{
                address, static_cast<std::uint64_t>(data.size())};
            assert(!capsule_audit::ranges_overlap(incoming, region.range));
        }
        Region region;
        region.range = PhysRange{
            address, static_cast<std::uint64_t>(data.size())};
        region.data = std::move(data);
        regions_.push_back(std::move(region));
    }

    bool read(PhysAddr address,
              std::size_t size,
              std::uint8_t* output) const override {
        if (size == 0) {
            return true;
        }
        if (output == nullptr) {
            return false;
        }
        const Region* region = find_region(address);
        if (region == nullptr) {
            return false;
        }
        std::uint64_t offset = address - region->range.base;
        if (offset + static_cast<std::uint64_t>(size) >
            region->data.size()) {
            return false;
        }
        std::memcpy(output, region->data.data() + offset, size);
        return true;
    }

    bool is_backed(PhysAddr address, std::size_t size) const override {
        if (size == 0) {
            return true;
        }
        const Region* region = find_region(address);
        if (region == nullptr) {
            return false;
        }
        std::uint64_t offset = address - region->range.base;
        return offset + static_cast<std::uint64_t>(size) <=
               region->data.size();
    }

    bool write_bytes(PhysAddr address,
                     const std::uint8_t* bytes,
                     std::size_t size) {
        if (size == 0) {
            return true;
        }
        Region* region = find_region(address);
        if (region == nullptr) {
            return false;
        }
        std::uint64_t offset = address - region->range.base;
        if (offset + static_cast<std::uint64_t>(size) >
            region->data.size()) {
            return false;
        }
        std::memcpy(region->data.data() + offset, bytes, size);
        return true;
    }

    std::uint8_t* mutable_ptr(PhysAddr address, std::size_t size) {
        Region* region = find_region(address);
        if (region == nullptr) {
            return nullptr;
        }
        std::uint64_t offset = address - region->range.base;
        if (offset + static_cast<std::uint64_t>(size) >
            region->data.size()) {
            return nullptr;
        }
        return region->data.data() + offset;
    }

private:
    struct Region {
        PhysRange range{};
        std::vector<std::uint8_t> data;
    };

    const Region* find_region(PhysAddr address) const {
        for (const Region& region : regions_) {
            PhysAddr end = region.range.base + region.range.length;
            if (address >= region.range.base && address < end) {
                return &region;
            }
        }
        return nullptr;
    }

    Region* find_region(PhysAddr address) {
        for (Region& region : regions_) {
            PhysAddr end = region.range.base + region.range.length;
            if (address >= region.range.base && address < end) {
                return &region;
            }
        }
        return nullptr;
    }

    std::vector<Region> regions_;
};

}  // namespace test_support
