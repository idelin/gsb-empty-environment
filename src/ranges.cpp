#include "tcg_opal/ranges.hpp"

#include <algorithm>
#include <sstream>

namespace tcg::opal {

bool LbaRange::valid() const {
    if (length == 0) {
        return false;
    }
    // Overflow-safe end computation.
    return length <= UINT64_MAX - start;
}

std::uint64_t LbaRange::end() const {
    return start + length;
}

bool LbaRange::contains(std::uint64_t lba) const {
    return valid() && lba >= start && lba < end();
}

bool LbaRange::overlaps(const LbaRange& other) const {
    if (!valid() || !other.valid()) {
        return false;
    }
    const std::uint64_t leftEnd = end();
    const std::uint64_t rightEnd = other.end();
    return start < rightEnd && other.start < leftEnd;
}

bool LbaRange::containsRange(const LbaRange& inner) const {
    return valid() && inner.valid() && inner.start >= start && inner.end() <= end();
}

AccessMode operator|(AccessMode a, AccessMode b) {
    return static_cast<AccessMode>(static_cast<std::uint8_t>(a) |
                                   static_cast<std::uint8_t>(b));
}

AccessMode operator&(AccessMode a, AccessMode b) {
    return static_cast<AccessMode>(static_cast<std::uint8_t>(a) &
                                   static_cast<std::uint8_t>(b));
}

bool hasRead(AccessMode mode) {
    return (static_cast<std::uint8_t>(mode) & static_cast<std::uint8_t>(AccessMode::Read)) != 0;
}

bool hasWrite(AccessMode mode) {
    return (static_cast<std::uint8_t>(mode) & static_cast<std::uint8_t>(AccessMode::Write)) != 0;
}

RangeTable::RangeTable(std::uint64_t capacityLba, std::uint32_t maxSubRanges)
    : capacityLba_(capacityLba), maxSubRanges_(maxSubRanges == 0 ? 8 : maxSubRanges) {}

Status RangeTable::initializeGlobal(bool readLocked, bool writeLocked) {
    if (capacityLba_ == 0) {
        return Status::fail(OpalError::InvalidLbaRange, "device capacity is zero");
    }
    LockingRange global;
    global.id = 0;
    global.name = "Global Range";
    global.lba = LbaRange{0, capacityLba_};
    global.exists = true;
    global.readLocked = readLocked;
    global.writeLocked = writeLocked;
    global.configVersion = nextConfigVersion_++;
    ranges_[0] = global;
    globalInitialized_ = true;
    return Status::success();
}

const LockingRange* RangeTable::find(std::uint32_t id) const {
    auto it = ranges_.find(id);
    return it == ranges_.end() ? nullptr : &it->second;
}

LockingRange* RangeTable::findMutable(std::uint32_t id) {
    auto it = ranges_.find(id);
    return it == ranges_.end() ? nullptr : &it->second;
}

std::vector<LockingRange> RangeTable::all() const {
    std::vector<LockingRange> result;
    result.reserve(ranges_.size());
    for (const auto& entry : ranges_) {
        result.push_back(entry.second);
    }
    return result;
}

Status RangeTable::validateGeometry(const LbaRange& lba) const {
    if (!lba.valid()) {
        return Status::fail(OpalError::InvalidLbaRange,
                             "range has zero length or wraps the LBA space");
    }
    if (lba.end() > capacityLba_) {
        std::ostringstream out;
        out << "range [" << lba.start << ", " << lba.end()
            << ") exceeds capacity " << capacityLba_;
        return Status::fail(OpalError::InvalidLbaRange, out.str());
    }
    return Status::success();
}

std::vector<std::uint32_t> RangeTable::overlappingIds(const LbaRange& candidate,
                                                     std::uint32_t excludeId) const {
    std::vector<std::uint32_t> ids;
    for (const auto& entry : ranges_) {
        const LockingRange& existing = entry.second;
        // The Global Range (id 0) contains every sub-range by design; that
        // containment is not a boundary conflict. Overlap enforcement applies
        // to the mutually exclusive sub-range set.
        if (existing.id == 0 || existing.id == excludeId) {
            continue;
        }
        if (existing.lba.overlaps(candidate)) {
            ids.push_back(existing.id);
        }
    }
    return ids;
}

bool RangeTable::hasOverlap(const LbaRange& candidate, std::uint32_t excludeId) const {
    return !overlappingIds(candidate, excludeId).empty();
}

Status RangeTable::configure(const LockingRange& range) {
    if (!globalInitialized_) {
        return Status::fail(OpalError::InternalError,
                            "global range must be initialized before sub-ranges");
    }

    Status geometry = validateGeometry(range.lba);
    if (!geometry.ok()) {
        return geometry;
    }

    const LockingRange* global = find(0);
    if (range.id == 0) {
        // The global range always spans the whole device; its lock policy can
        // be updated but its extent is fixed by the device capacity.
        if (range.lba.start != 0 || range.lba.length != capacityLba_) {
            return Status::fail(OpalError::GlobalRangeImmutableExtent,
                                "global range extent is fixed to [0, capacity)");
        }
        LockingRange updated = range;
        updated.id = 0;
        updated.exists = true;
        updated.lba = global->lba;
        updated.configVersion = nextConfigVersion_++;
        ranges_[0] = updated;
        return Status::success();
    }

    if (range.id == 0xFFFFFFFFu) {
        return Status::fail(OpalError::InvalidArgument, "reserved range id");
    }

    if (ranges_.size() - (ranges_.count(range.id) ? 1 : 0) >= maxSubRanges_ + 1) {
        // ranges_ always contains id 0; count sub-ranges excluding it.
        std::uint32_t subCount = 0;
        for (const auto& entry : ranges_) {
            if (entry.second.id != 0) {
                ++subCount;
            }
        }
        const bool replacing = ranges_.count(range.id) != 0;
        if (!replacing && subCount >= maxSubRanges_) {
            return Status::fail(OpalError::RangeLimitExceeded,
                                "at most " + std::to_string(maxSubRanges_) + " sub-ranges");
        }
    }

    if (!global->lba.containsRange(range.lba)) {
        return Status::fail(OpalError::RangeNotContained,
                            "sub-range must be contained in the global LBA extent");
    }

    const std::vector<std::uint32_t> conflicts = overlappingIds(range.lba, range.id);
    if (!conflicts.empty()) {
        std::ostringstream out;
        out << "range id " << range.id << " overlaps existing range id";
        for (std::size_t i = 0; i < conflicts.size(); ++i) {
            out << (i == 0 ? ' ' : ',') << conflicts[i];
        }
        return Status::fail(OpalError::RangeOverlap, out.str());
    }

    LockingRange stored = range;
    stored.id = range.id;
    stored.exists = true;
    stored.configVersion = nextConfigVersion_++;
    ranges_[range.id] = stored;
    return Status::success();
}

Status RangeTable::remove(std::uint32_t id) {
    if (id == 0) {
        return Status::fail(OpalError::AuthorityDenied, "global range cannot be removed");
    }
    auto it = ranges_.find(id);
    if (it == ranges_.end()) {
        return Status::fail(OpalError::RangeNotFound, "range id " + std::to_string(id));
    }
    ranges_.erase(it);
    return Status::success();
}

const LockingRange& RangeTable::resolve(std::uint64_t lba) const {
    const LockingRange* best = find(0);
    std::uint64_t bestLength = UINT64_MAX;
    for (const auto& entry : ranges_) {
        const LockingRange& candidate = entry.second;
        if (candidate.id == 0 || !candidate.exists) {
            continue;
        }
        if (candidate.lba.contains(lba) && candidate.lba.length < bestLength) {
            best = &candidate;
            bestLength = candidate.lba.length;
        }
    }
    return *best;
}

AccessDecision RangeTable::evaluate(std::uint64_t lba, AccessMode mode) const {
    AccessDecision decision;
    const LockingRange& range = resolve(lba);
    decision.rangeId = range.id;
    decision.readLocked = range.readLocked;
    decision.writeLocked = range.writeLocked;

    const bool readBlocked = hasRead(mode) && range.readLocked && range.readLockingEnabled;
    const bool writeBlocked = hasWrite(mode) && range.writeLocked && range.writeLockingEnabled;
    if (readBlocked || writeBlocked) {
        decision.allowed = false;
        decision.reason = OpalError::RangeLocked;
        std::ostringstream out;
        out << "LBA " << lba << " resolved to range " << range.id
            << " (readLocked=" << range.readLocked
            << ", writeLocked=" << range.writeLocked << ')';
        decision.detail = out.str();
        return decision;
    }
    decision.allowed = true;
    decision.reason = OpalError::Ok;
    return decision;
}

Status RangeTable::setLockState(std::uint32_t id, bool readLocked, bool writeLocked) {
    LockingRange* range = findMutable(id);
    if (range == nullptr) {
        return Status::fail(OpalError::RangeNotFound, "range id " + std::to_string(id));
    }
    range->readLocked = readLocked;
    range->writeLocked = writeLocked;
    range->configVersion = nextConfigVersion_++;
    return Status::success();
}

Status RangeTable::validateBoundaries() const {
    if (!globalInitialized_) {
        return Status::fail(OpalError::InternalError, "global range not initialized");
    }
    const LockingRange* global = find(0);
    if (global == nullptr || !global->lba.valid() || global->lba.end() > capacityLba_) {
        return Status::fail(OpalError::InvalidLbaRange, "global range geometry invalid");
    }
    std::vector<LockingRange> subRanges;
    for (const auto& entry : ranges_) {
        const LockingRange& range = entry.second;
        if (range.id == 0) {
            continue;
        }
        if (!range.lba.valid() || range.lba.end() > capacityLba_) {
            return Status::fail(OpalError::InvalidLbaRange,
                                "range " + std::to_string(range.id) + " geometry invalid");
        }
        if (!global->lba.containsRange(range.lba)) {
            return Status::fail(OpalError::RangeNotContained,
                                "range " + std::to_string(range.id) + " escapes global extent");
        }
        subRanges.push_back(range);
    }
    for (std::size_t i = 0; i < subRanges.size(); ++i) {
        for (std::size_t j = i + 1; j < subRanges.size(); ++j) {
            if (subRanges[i].lba.overlaps(subRanges[j].lba)) {
                return Status::fail(OpalError::RangeOverlap,
                                    "ranges " + std::to_string(subRanges[i].id) + " and " +
                                    std::to_string(subRanges[j].id) + " overlap");
            }
        }
    }
    return Status::success();
}

} // namespace tcg::opal
