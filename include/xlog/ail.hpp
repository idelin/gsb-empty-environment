#pragma once

#include <cstddef>
#include <map>
#include <set>
#include <vector>

#include "xlog/types.hpp"

namespace xlog {

// Active Item List. Entries are ordered strictly by ascending LSN. An object
// may appear at several LSNs; inserting a newer checkpoint never moves or
// removes its older LSN position, so the log tail cannot skip unflushed older
// modifications. The class is externally synchronized by LogManager.
class ActiveItemList {
public:
    // Inserts every object at commit_lsn. Pre-existing entries (including the
    // object's older LSN) are left untouched.
    void insert(Lsn commit_lsn, const std::vector<ObjectId>& objects);

    // Removes the object's oldest LSN entry after that version reached disk.
    // Returns the LSN removed, or kInvalidLsn if the object was absent.
    Lsn removeOldest(ObjectId object_id);

    // Batch push: removes every entry with LSN <= target_lsn. The result groups
    // affected objects (each once) and the maximum removed LSN, allowing the
    // caller to sink each object once and then reclaim the log prefix.
    struct Batch {
        std::vector<ObjectId> objects;
        // Exact (lsn, object_id) membership removed, for rollback on I/O error.
        std::vector<std::pair<Lsn, ObjectId>> entries;
        Lsn max_lsn{kInvalidLsn};
        bool empty() const { return objects.empty(); }
    };
    Batch takeUpToLsn(Lsn target_lsn);

    // Re-inserts entries taken by takeUpToLsn when writeback fails, restoring
    // the exact previous LSN/object membership.
    void reinsert(const std::vector<std::pair<Lsn, ObjectId>>& entries);

    Lsn oldestLsn() const;
    Lsn oldestLsnFor(ObjectId object_id) const;
    // Returns the (lsn, object_id) pair at the front of the LSN ordering.
    bool oldestEntry(Lsn& lsn, ObjectId& object_id) const;
    bool contains(ObjectId object_id) const;
    std::size_t size() const;
    std::size_t objectCount() const;
    bool empty() const;

private:
    std::map<Lsn, std::set<ObjectId>> by_lsn_;
    std::map<ObjectId, std::set<Lsn>> by_object_;
};

}  // namespace xlog
