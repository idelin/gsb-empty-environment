#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "capsule_audit/types.hpp"

namespace capsule_audit {

// Read-only snapshot of a platform physical address space.
// Implementations must return false for any unbacked/MMIO/denied address.
class IPhysicalMemory {
public:
    virtual ~IPhysicalMemory() = default;

    virtual bool read(PhysAddr address,
                      std::size_t size,
                      std::uint8_t* output) const = 0;

    virtual bool is_backed(PhysAddr address, std::size_t size) const = 0;
};

// Snapshot of a single contiguous DRAM window mapped at physical base address.
class FlatSnapshotMemory final : public IPhysicalMemory {
public:
    FlatSnapshotMemory(PhysAddr base_address, std::vector<std::uint8_t> snapshot);

    bool read(PhysAddr address,
              std::size_t size,
              std::uint8_t* output) const override;

    bool is_backed(PhysAddr address, std::size_t size) const override;

    PhysAddr base_address() const noexcept { return base_address_; }
    std::uint64_t size() const noexcept {
        return static_cast<std::uint64_t>(snapshot_.size());
    }

private:
    bool contains(PhysAddr address, std::uint64_t size) const noexcept;

    PhysAddr base_address_;
    std::vector<std::uint8_t> snapshot_;
};

std::uint16_t load_le16(const std::uint8_t* bytes) noexcept;
std::uint32_t load_le32(const std::uint8_t* bytes) noexcept;
std::uint64_t load_le64(const std::uint8_t* bytes) noexcept;

bool add_checked(PhysAddr base,
                 std::uint64_t length,
                 PhysAddr& end) noexcept;

}  // namespace capsule_audit
