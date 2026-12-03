#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "tcg_opal/types.hpp"

namespace tcg::opal {

// Half-open LBA interval [start, start + length). Mirrors the Opal
// RangeStart / RangeLength columns.
struct LbaRange {
    std::uint64_t start = 0;
    std::uint64_t length = 0;

    bool valid() const;
    std::uint64_t end() const;
    bool contains(std::uint64_t lba) const;
    // True when the two half-open intervals share at least one LBA.
    bool overlaps(const LbaRange& other) const;
    // True when this interval fully contains `inner`.
    bool containsRange(const LbaRange& inner) const;
    std::uint64_t lbaCount() const { return length; }
};

enum class AccessMode : std::uint8_t {
    None = 0,
    Read = 1,
    Write = 2,
    ReadWrite = 3,
};

AccessMode operator|(AccessMode a, AccessMode b);
AccessMode operator&(AccessMode a, AccessMode b);
bool hasRead(AccessMode mode);
bool hasWrite(AccessMode mode);

// One Locking Range. id == 0 is the Global Range (Range 0); ids >= 1 are
// sub-ranges. The lock booleans are the live enforcement state; the
// locking-enabled booleans are policy that permits the corresponding lock.
struct LockingRange {
    std::uint32_t id = 0;
    std::string name;
    LbaRange lba;

    bool exists = false;
    bool enabled = true;              // LockingRange Enabled
    bool readLockingEnabled = true;   // ReadLockEnabled
    bool writeLockingEnabled = true;  // WriteLockEnabled
    bool readLocked = true;           // current ReadLocked state (factory locked)
    bool writeLocked = true;          // current WriteLocked state (factory locked)

    // Authority allowed to unlock this range directly (0 = admin only).
    std::uint32_t ownerRangeUser = 0;
    std::uint64_t configVersion = 0;
};

struct AccessDecision {
    bool allowed = false;
    std::uint32_t rangeId = 0;
    bool readLocked = true;
    bool writeLocked = true;
    OpalError reason = OpalError::Ok;
    std::string detail;
};

// Maintains the global range and the mutually exclusive sub-range boundary
// set. All configuration mutations pass through overlap/containment checks;
// the data path resolves the most specific range covering an LBA.
class RangeTable {
public:
    RangeTable() = default;
    RangeTable(std::uint64_t capacityLba, std::uint32_t maxSubRanges = 8);

    std::uint64_t capacityLba() const { return capacityLba_; }
    std::uint32_t maxSubRanges() const { return maxSubRanges_; }

    // Create the Global Range (id 0) covering [0, capacityLba). Factory state
    // is fully locked, matching a provisioned SED before authentication.
    Status initializeGlobal(bool readLocked = true, bool writeLocked = true);
    bool globalInitialized() const { return globalInitialized_; }

    const LockingRange* find(std::uint32_t id) const;
    LockingRange* findMutable(std::uint32_t id);
    std::vector<LockingRange> all() const;
    std::size_t size() const { return ranges_.size(); }

    // Insert or replace a range. Enforces:
    //  * valid LBA geometry inside the device capacity;
    //  * id 0 stays the global extent [0, capacity);
    //  * sub-ranges fit inside the global extent;
    //  * sub-ranges are pairwise disjoint (overlapping ranges are rejected so
    //    an overlapping session can never hijack another range's LBAs).
    Status configure(const LockingRange& range);

    // Remove a sub-range. The global range cannot be removed.
    Status remove(std::uint32_t id);

    // All ids whose extent overlaps `candidate`, optionally excluding one id
    // (used when replacing an existing range).
    std::vector<std::uint32_t> overlappingIds(const LbaRange& candidate,
                                              std::uint32_t excludeId = 0) const;
    bool hasOverlap(const LbaRange& candidate, std::uint32_t excludeId = 0) const;

    // Resolve the effective range for an LBA: the smallest configured
    // sub-range containing it, otherwise the global range.
    const LockingRange& resolve(std::uint64_t lba) const;

    // Evaluate the current lock state for a data access.
    AccessDecision evaluate(std::uint64_t lba, AccessMode mode) const;

    // Direct lock-state mutation (caller has already authorized the session).
    Status setLockState(std::uint32_t id, bool readLocked, bool writeLocked);

    // Whole-table invariant check, useful for firmware self-test.
    Status validateBoundaries() const;

private:
    Status validateGeometry(const LbaRange& lba) const;

    std::uint64_t capacityLba_ = 0;
    std::uint32_t maxSubRanges_ = 8;
    bool globalInitialized_ = false;
    std::map<std::uint32_t, LockingRange> ranges_;
    std::uint64_t nextConfigVersion_ = 1;
};

} // namespace tcg::opal
