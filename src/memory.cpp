#include "radix_audit/memory.hpp"

#include "radix_audit/endian.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace radix_audit {

ContiguousMemory::ContiguousMemory(uint64_t base, std::vector<uint8_t> bytes)
    : base_(base), bytes_(std::move(bytes)) {}

bool ContiguousMemory::read(uint64_t physical_address, uint8_t* output,
                            std::size_t length) const {
    if (length == 0) {
        return true;
    }
    if (physical_address < base_) {
        return false;
    }
    const uint64_t offset = physical_address - base_;
    if (offset >= bytes_.size() || length > bytes_.size() - offset) {
        return false;
    }
    std::memcpy(output, bytes_.data() + static_cast<std::size_t>(offset), length);
    return true;
}

bool ContiguousMemory::containsRange(uint64_t physical_address,
                                     std::size_t length) const {
    if (length == 0) {
        return true;
    }
    if (physical_address < base_) {
        return false;
    }
    const uint64_t offset = physical_address - base_;
    return offset < bytes_.size() &&
           static_cast<uint64_t>(length) <= static_cast<uint64_t>(bytes_.size()) - offset;
}

void MemorySnapshot::addRegion(uint64_t base, std::vector<uint8_t> bytes) {
    regions_.push_back(Region{base, std::move(bytes)});
}

void MemorySnapshot::addZeroRegion(uint64_t base, std::size_t size) {
    addRegion(base, std::vector<uint8_t>(size, 0));
}

const MemorySnapshot::Region* MemorySnapshot::findRegion(
    uint64_t physical_address, std::size_t length) const {
    for (const Region& region : regions_) {
        if (region.bytes.empty()) {
            continue;
        }
        if (physical_address < region.base) {
            continue;
        }
        const uint64_t offset = physical_address - region.base;
        if (offset < region.bytes.size() &&
            static_cast<uint64_t>(length) <=
                static_cast<uint64_t>(region.bytes.size()) - offset) {
            return &region;
        }
    }
    return nullptr;
}

bool MemorySnapshot::read(uint64_t physical_address, uint8_t* output,
                           std::size_t length) const {
    const Region* region = findRegion(physical_address, length);
    if (region == nullptr) {
        return false;
    }
    const std::size_t offset =
        static_cast<std::size_t>(physical_address - region->base);
    std::memcpy(output, region->bytes.data() + offset, length);
    return true;
}

bool MemorySnapshot::containsRange(uint64_t physical_address,
                                    std::size_t length) const {
    return findRegion(physical_address, length) != nullptr;
}

bool MemorySnapshot::writeByte(uint64_t physical_address, uint8_t value) {
    for (Region& region : regions_) {
        if (physical_address < region.base) {
            continue;
        }
        const uint64_t offset = physical_address - region.base;
        if (offset < region.bytes.size()) {
            region.bytes[static_cast<std::size_t>(offset)] = value;
            return true;
        }
    }
    return false;
}

bool MemorySnapshot::writeBe16(uint64_t physical_address, uint16_t value) {
    uint8_t bytes[2];
    endian::store_be16(bytes, value);
    return writeByte(physical_address, bytes[0]) &&
           writeByte(physical_address + 1, bytes[1]);
}

bool MemorySnapshot::writeBe32(uint64_t physical_address, uint32_t value) {
    uint8_t bytes[4];
    endian::store_be32(bytes, value);
    for (std::size_t i = 0; i < 4; ++i) {
        if (!writeByte(physical_address + i, bytes[i])) {
            return false;
        }
    }
    return true;
}

bool MemorySnapshot::writeBe64(uint64_t physical_address, uint64_t value) {
    uint8_t bytes[8];
    endian::store_be64(bytes, value);
    for (std::size_t i = 0; i < 8; ++i) {
        if (!writeByte(physical_address + i, bytes[i])) {
            return false;
        }
    }
    return true;
}

}  // namespace radix_audit
