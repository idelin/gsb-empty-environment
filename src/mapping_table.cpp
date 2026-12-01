#include "zns/mapping_table.hpp"

namespace zns {

bool operator==(const PhysicalLocation& lhs,
               const PhysicalLocation& rhs) noexcept {
    return lhs.zone_id == rhs.zone_id && lhs.sector == rhs.sector &&
           lhs.block_sectors == rhs.block_sectors;
}

const MappingEntry* MappingTable::find(uint64_t lba) const noexcept {
    const auto iterator = entries_.find(lba);
    if (iterator == entries_.end()) {
        return nullptr;
    }
    return &iterator->second;
}

std::optional<MappingEntry> MappingTable::put(
    uint64_t lba, PhysicalLocation location, uint64_t version,
    uint64_t allocation_sequence) {
    MappingEntry replacement{lba, location, version, allocation_sequence};
    const auto iterator = entries_.find(lba);
    if (iterator == entries_.end()) {
        entries_.emplace(lba, replacement);
        return std::nullopt;
    }
    MappingEntry previous = iterator->second;
    iterator->second = replacement;
    return previous;
}

bool MappingTable::erase(uint64_t lba) noexcept {
    return entries_.erase(lba) != 0U;
}

void MappingTable::clear() noexcept {
    entries_.clear();
}

std::size_t MappingTable::size() const noexcept {
    return entries_.size();
}

std::vector<MappingEntry> MappingTable::entries() const {
    std::vector<MappingEntry> result;
    result.reserve(entries_.size());
    for (const auto& pair : entries_) {
        result.push_back(pair.second);
    }
    return result;
}

}  // namespace zns
