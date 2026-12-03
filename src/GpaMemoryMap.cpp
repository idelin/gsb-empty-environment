#include "vsafe/GpaMemoryMap.hpp"

#include "vsafe/VsafeCommon.hpp"

#include <cstring>

namespace vsafe {

bool GpaMemoryMap::addRegion(uint64_t base, uint64_t size, GpaAccess access) {
    uint64_t end = 0;
    if (!addNoOverflow(base, size, end) || size == 0) {
        return false;
    }
    for (const GpaRegion& existing : regions_) {
        uint64_t existingEnd = existing.base + existing.size; // validated on insert
        const bool overlaps = base < existingEnd && existing.base < end;
        if (overlaps) {
            return false;
        }
    }
    regions_.push_back(GpaRegion{base, size, access});
    return true;
}

bool GpaMemoryMap::addRegion(const GpaRegion& region) {
    return addRegion(region.base, region.size, region.access);
}

void GpaMemoryMap::setReadCallback(GpaReadCallback callback) {
    readCallback_ = std::move(callback);
}

bool GpaMemoryMap::hasReadCallback() const {
    return static_cast<bool>(readCallback_);
}

const std::vector<GpaRegion>& GpaMemoryMap::regions() const {
    return regions_;
}

bool GpaMemoryMap::addNoOverflow(uint64_t addr, uint64_t length, uint64_t& end) {
    if (length > UINT64_MAX - addr) {
        return false;
    }
    end = addr + length;
    return true;
}

const GpaRegion* GpaMemoryMap::findRegion(uint64_t addr, uint64_t length,
                                         bool requireWrite) const {
    uint64_t end = 0;
    if (!addNoOverflow(addr, length, end)) {
        return nullptr;
    }
    for (const GpaRegion& region : regions_) {
        const uint64_t regionEnd = region.base + region.size; // safe: insert checked
        if (addr < region.base || end > regionEnd) {
            continue;
        }
        const bool granted = requireWrite ? hasWrite(region.access)
                                          : hasRead(region.access);
        if (granted) {
            return &region;
        }
    }
    return nullptr;
}

bool GpaMemoryMap::contains(uint64_t addr, uint64_t length, bool requireWrite) const {
    return findRegion(addr, length, requireWrite) != nullptr;
}

bool GpaMemoryMap::read(uint64_t gpa, void* dst, uint64_t length) const {
    if (!readCallback_ || dst == nullptr) {
        return false;
    }
    return readCallback_(gpa, dst, length);
}

bool GpaMemoryMap::readLe16(uint64_t gpa, uint16_t& out) const {
    uint8_t raw[sizeof(uint16_t)] = {};
    if (!read(gpa, raw, sizeof(raw))) {
        return false;
    }
    out = le16Decode(raw);
    return true;
}

bool GpaMemoryMap::readLe32(uint64_t gpa, uint32_t& out) const {
    uint8_t raw[sizeof(uint32_t)] = {};
    if (!read(gpa, raw, sizeof(raw))) {
        return false;
    }
    out = le32Decode(raw);
    return true;
}

bool GpaMemoryMap::readLe64(uint64_t gpa, uint64_t& out) const {
    uint8_t raw[sizeof(uint64_t)] = {};
    if (!read(gpa, raw, sizeof(raw))) {
        return false;
    }
    out = le64Decode(raw);
    return true;
}

} // namespace vsafe
