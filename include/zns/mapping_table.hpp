#pragma once

#include "zns/types.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace zns {

struct PhysicalLocation {
    uint32_t zone_id = 0;
    uint32_t sector = 0;
    uint32_t block_sectors = 1;
};

bool operator==(const PhysicalLocation& lhs,
                const PhysicalLocation& rhs) noexcept;

struct MappingEntry {
    uint64_t lba = 0;
    PhysicalLocation location{};
    uint64_t version = 0;
    uint64_t allocation_sequence = 0;
};

class MappingTable {
public:
    const MappingEntry* find(uint64_t lba) const noexcept;
    std::optional<MappingEntry> put(uint64_t lba,
                                   PhysicalLocation location,
                                   uint64_t version,
                                   uint64_t allocation_sequence);
    bool erase(uint64_t lba) noexcept;
    void clear() noexcept;
    std::size_t size() const noexcept;
    std::vector<MappingEntry> entries() const;

private:
    std::map<uint64_t, MappingEntry> entries_;
};

}  // namespace zns
