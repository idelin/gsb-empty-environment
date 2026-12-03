#pragma once

#include <vector>

#include "address.hpp"
#include "entry.hpp"
#include "types.hpp"

namespace iopmp {

struct PriorityIssue {
    EntryIndex higher;  // lower-index entry that shadows the other
    EntryIndex lower;
    Region overlap;
};

struct PriorityReport {
    bool wellOrdered = true;
    std::vector<PriorityIssue> issues;
};

// A memory domain: an ordered, priority-decoded entry table plus the MDLCK
// domain lock. Entry 0 has the highest priority; the first matching entry
// decides (default-deny when nothing matches).
class MemoryDomain {
public:
    MemoryDomain() = default;

    static Result<MemoryDomain> create(std::size_t entryCount,
                                      const AddressGeometry& geom);

    std::size_t entryCount() const { return entries_.size(); }
    const IopmpEntry& entry(EntryIndex index) const;
    const AddressGeometry& geometry() const { return geom_; }
    bool locked() const { return domainLocked_; }

    Status programEntry(EntryIndex index, const EntryConfig& config);
    Status lockEntry(EntryIndex index);

    // MDLCK: freeze the whole domain. Afterwards no entry may be rewritten
    // or individually (un)locked; only an explicit reset clears the state.
    void lockDomain();

    // Enforce entry-order priority over one physical address.
    Decision check(Pa address, AccessType access) const;

    // Decode every active entry to its byte region.
    std::vector<Region> decodeRegions() const;

    // Detect lower-index entries that shadow higher-index entries. Sharing an
    // address is only flagged when the conflicting permission bits differ.
    PriorityReport analyzePriority() const;

    void reset();

private:
    MemoryDomain(std::size_t entryCount, const AddressGeometry& geom);

    std::uint64_t previousRegister(EntryIndex index) const;

    AddressGeometry geom_{};
    std::vector<IopmpEntry> entries_;
    bool domainLocked_ = false;
};

inline MemoryDomain::MemoryDomain(std::size_t entryCount,
                                  const AddressGeometry& geom)
    : geom_(geom), entries_(entryCount) {}

inline Result<MemoryDomain> MemoryDomain::create(
    std::size_t entryCount, const AddressGeometry& geom) {
    if (entryCount == 0) {
        return Status::InvalidArgument;
    }
    return MemoryDomain(entryCount, geom);
}

inline const IopmpEntry& MemoryDomain::entry(EntryIndex index) const {
    return entries_.at(index);
}

inline std::uint64_t MemoryDomain::previousRegister(EntryIndex index) const {
    // TOR's lower bound is the address register of the nearest preceding
    // non-OFF entry; OFF entries in between still retain their register but
    // do not define a region boundary.
    // Index 0 has no predecessor and implicitly starts at address 0, as in
    // the PMP/IOPMP TOR convention.
    for (EntryIndex cursor = index; cursor > 0;) {
        --cursor;
        if (entries_[cursor].mode() != AddressMode::Off) {
            return entries_[cursor].addressReg();
        }
    }
    return 0u;
}

inline Status MemoryDomain::programEntry(EntryIndex index,
                                         const EntryConfig& config) {
    if (index >= entries_.size()) {
        return Status::OutOfRange;
    }
    if (domainLocked_) {
        return Status::DomainLocked;
    }
    return entries_[index].program(config, previousRegister(index), geom_);
}

inline Status MemoryDomain::lockEntry(EntryIndex index) {
    if (index >= entries_.size()) {
        return Status::OutOfRange;
    }
    if (domainLocked_) {
        return Status::DomainLocked;
    }
    entries_[index].lock();
    return Status::Ok;
}

inline void MemoryDomain::lockDomain() {
    domainLocked_ = true;
    for (auto& entry : entries_) {
        entry.lock();
    }
}

inline Decision MemoryDomain::check(Pa address, AccessType access) const {
    if (!geom_.isPaInRange(address)) {
        return Decision::deny();
    }
    for (EntryIndex index = 0; index < entries_.size(); ++index) {
        const IopmpEntry& current = entries_[index];
        if (current.mode() == AddressMode::Off) {
            continue;
        }
        auto region = decodeRegion(current.mode(), current.addressReg(),
                                   previousRegister(index), geom_);
        if (!region || region.value().empty()) {
            continue;
        }
        if (!region.value().contains(address)) {
            continue;
        }
        if (current.permits(access)) {
            return Decision::allow(index, 0);
        }
        return Decision::denyMatched(index, 0);
    }
    return Decision::deny();  // default-deny
}

inline std::vector<Region> MemoryDomain::decodeRegions() const {
    std::vector<Region> regions;
    regions.reserve(entries_.size());
    for (EntryIndex index = 0; index < entries_.size(); ++index) {
        const IopmpEntry& current = entries_[index];
        if (current.mode() == AddressMode::Off) {
            regions.push_back(Region{});
            continue;
        }
        auto region = decodeRegion(current.mode(), current.addressReg(),
                                   previousRegister(index), geom_);
        regions.push_back(region ? region.value() : Region{});
    }
    return regions;
}

inline PriorityReport MemoryDomain::analyzePriority() const {
    PriorityReport report;
    const std::vector<Region> regions = decodeRegions();
    for (EntryIndex lower = 0; lower < entries_.size(); ++lower) {
        if (regions[lower].empty()) {
            continue;
        }
        for (EntryIndex higher = 0; higher < lower; ++higher) {
            if (regions[higher].empty()) {
                continue;
            }
            const Pa low = regions[higher].base > regions[lower].base
                               ? regions[higher].base
                               : regions[lower].base;
            const Pa high = regions[higher].top < regions[lower].top
                                ? regions[higher].top
                                : regions[lower].top;
            if (low >= high) {
                continue;
            }
            const IopmpEntry& hi = entries_[higher];
            const IopmpEntry& lo = entries_[lower];
            if (hi.readable() == lo.readable() &&
                hi.writable() == lo.writable()) {
                continue;  // identical policy, shadowing is harmless
            }
            report.wellOrdered = false;
            report.issues.push_back(PriorityIssue{higher, lower,
                                                  Region{low, high}});
        }
    }
    return report;
}

inline void MemoryDomain::reset() {
    domainLocked_ = false;
    for (auto& entry : entries_) {
        entry.reset();
    }
}

}  // namespace iopmp
